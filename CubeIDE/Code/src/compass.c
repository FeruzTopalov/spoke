/*
    SPOKE

    file: compass.c
*/



#include "stm32f10x.h"
#include <string.h>
#include <math.h>
#include "i2c.h"
#include "compass.h"
#include "sensors.h"
#include "service.h"
#include "lcd.h"
#include "settings.h"
#include "gpio.h"
#include "gps.h"
#include "lrns.h"
#include "menu.h"
#include "timer.h"
#include "main.h"



#define GPS_SPEED_THRS				(2)
#define CAL_BIN_COUNT				(24)
#define MAG_Z_GAIN					(1.125f)
#define PI_F						(3.14159265358979323846f)



typedef struct
{
	int16_t v[3];
	uint32_t age;
} sensor_bin_t;


uint8_t compass_availability = COMPASS_IS_NOT_AVAILABLE;
struct acc_data *p_acceleration;
struct mag_data *p_magnetic_field;
struct settings_struct *p_settings;
struct gps_num_struct *p_gps_num;
float north;
uint8_t gps_course = 0;
uint8_t north_ready = 0;
uint8_t last_valid = 0;

uint8_t acc_availaility = 0;
uint8_t mag_availaility = 0;

static sensor_bin_t mag_bins[CAL_BIN_COUNT];
static sensor_bin_t acc_bins[CAL_BIN_COUNT];
static uint32_t mag_fit_last;
static uint32_t acc_fit_last;
static uint32_t invalid_since;
static uint32_t last_save_time;
static uint8_t calibration_dirty;

static float wrap_pi(float angle)
{
	while (angle > PI_F)
	{
		angle -= 2.0f * PI_F;
	}
	while (angle < -PI_F)
	{
		angle += 2.0f * PI_F;
	}
	return angle;
}

static uint8_t linear_solve(float a[6][7], uint8_t n, float *x)
{
	for (uint8_t col = 0; col < n; col++)
	{
		uint8_t pivot = col;
		float pivot_abs = fabsf(a[col][col]);
		for (uint8_t row = col + 1; row < n; row++)
		{
			float row_abs = fabsf(a[row][col]);
			if (row_abs > pivot_abs)
			{
				pivot_abs = row_abs;
				pivot = row;
			}
		}
		if (pivot_abs < 1.0e-5f)
		{
			return 0;
		}
		if (pivot != col)
		{
			for (uint8_t k = col; k <= n; k++)
			{
				float tmp = a[col][k];
				a[col][k] = a[pivot][k];
				a[pivot][k] = tmp;
			}
		}
		float pivot_value = a[col][col];
		for (uint8_t k = col; k <= n; k++)
		{
			a[col][k] /= pivot_value;
		}
		for (uint8_t row = 0; row < n; row++)
		{
			if (row == col)
			{
				continue;
			}
			float factor = a[row][col];
			for (uint8_t k = col; k <= n; k++)
			{
				a[row][k] -= factor * a[col][k];
			}
		}
	}
	for (uint8_t i = 0; i < n; i++)
	{
		x[i] = a[i][n];
	}
	return 1;
}

static uint8_t fit_sphere(sensor_bin_t *bins, float *offset, float *radius, float *fit_error)
{
	uint8_t count = 0;
	for (uint8_t i = 0; i < CAL_BIN_COUNT; i++)
	{
		if (bins[i].age == 0)
		{
			continue;
		}
		count++;
	}
	if (count < 8)
	{
		return 0;
	}

	float sum_x = 0.0f, sum_y = 0.0f, sum_z = 0.0f;
	for (uint8_t i = 0; i < CAL_BIN_COUNT; i++)
	{
		if (bins[i].age == 0)
		{
			continue;
		}
		sum_x += bins[i].v[0] / 256.0f;
		sum_y += bins[i].v[1] / 256.0f;
		sum_z += bins[i].v[2] / 256.0f;
	}
	float cx = sum_x / count;
	float cy = sum_y / count;
	float cz = sum_z / count;
	float sys[4][5] = {{0}};
	for (uint8_t i = 0; i < CAL_BIN_COUNT; i++)
	{
		if (bins[i].age == 0)
		{
			continue;
		}
		float x = bins[i].v[0] / 256.0f - cx;
		float y = bins[i].v[1] / 256.0f - cy;
		float z = bins[i].v[2] / 256.0f - cz;
		float r2 = x*x + y*y + z*z;
		float q[4] = {x, y, z, 1.0f};
		for (uint8_t row = 0; row < 4; row++)
		{
			for (uint8_t col = 0; col < 4; col++)
			{
				sys[row][col] += q[row] * q[col];
			}
			sys[row][4] += q[row] * r2;
		}
	}
	float sol[4];
	float gauss[6][7];
	for (uint8_t i = 0; i < 4; i++)
	{
		for (uint8_t j = 0; j < 5; j++)
		{
			gauss[i][j] = sys[i][j];
		}
	}
	if (!linear_solve(gauss, 4, sol))
	{
		return 0;
	}
	float vx = sol[0] / 2.0f;
	float vy = sol[1] / 2.0f;
	float vz = sol[2] / 2.0f;
	float r = sqrtf(sol[3] + vx*vx + vy*vy + vz*vz);
	if (!isfinite(r) || r < 20.0f)
	{
		return 0;
	}
	offset[0] = (cx + vx) * 256.0f;
	offset[1] = (cy + vy) * 256.0f;
	offset[2] = (cz + vz) * 256.0f;
	*radius = r * 256.0f;

	float error = 0.0f;
	for (uint8_t i = 0; i < CAL_BIN_COUNT; i++)
	{
		if (bins[i].age == 0)
		{
			continue;
		}
		float dx = bins[i].v[0] - offset[0];
		float dy = bins[i].v[1] - offset[1];
		float dz = bins[i].v[2] - offset[2];
		error += fabsf(sqrtf(dx*dx + dy*dy + dz*dz) - *radius);
	}
	*fit_error = (error / count) / *radius;
	return 1;
}

static uint8_t bin_index(const float v[3])
{
	uint8_t octant = 0;
	uint8_t dominant;
	float ax = fabsf(v[0]);
	float ay = fabsf(v[1]);
	float az = fabsf(v[2]);
	if ((ax >= ay) && (ax >= az))
	{
		dominant = 0;
	}
	else if (ay >= az)
	{
		dominant = 1;
	}
	else
	{
		dominant = 2;
	}
	if (v[0] >= 0.0f) octant |= 1;
	if (v[1] >= 0.0f) octant |= 2;
	if (v[2] >= 0.0f) octant |= 4;
	return dominant * 8 + octant;
}

static uint8_t count_bins(sensor_bin_t *bins)
{
	uint8_t count = 0;
	for (uint8_t i = 0; i < CAL_BIN_COUNT; i++)
	{
		if (bins[i].age != 0)
		{
			count++;
		}
	}
	return count;
}

static void feed_bin(sensor_bin_t *bins, const float v[3], uint32_t now)
{
	uint8_t index = bin_index(v);
	if (bins[index].age == 0)
	{
		bins[index].v[0] = (int16_t)v[0];
		bins[index].v[1] = (int16_t)v[1];
		bins[index].v[2] = (int16_t)v[2];
		bins[index].age = (now == 0) ? 1 : now;
		return;
	}
	if ((now - bins[index].age) < 120)
	{
		return;
	}
	if (absv(bins[index].v[0] - (int16_t)v[0]) < 12 &&
		absv(bins[index].v[1] - (int16_t)v[1]) < 12 &&
		absv(bins[index].v[2] - (int16_t)v[2]) < 12)
	{
		return;
	}
	bins[index].v[0] = (int16_t)v[0];
	bins[index].v[1] = (int16_t)v[1];
	bins[index].v[2] = (int16_t)v[2];
	bins[index].age = (now == 0) ? 1 : now;
}

static uint8_t fit_ellipsoid(sensor_bin_t *bins, float *offset, float *scale, float *fit_error)
{
	uint8_t count = count_bins(bins);
	if (count < 18)
	{
		return 0;
	}
	float sys[6][7] = {{0}};
	for (uint8_t i = 0; i < CAL_BIN_COUNT; i++)
	{
		if (bins[i].age == 0)
		{
			continue;
		}
		float x = bins[i].v[0] / 256.0f;
		float y = bins[i].v[1] / 256.0f;
		float z = bins[i].v[2] / 256.0f;
		float q[6] = {x*x, y*y, z*z, x, y, z};
		for (uint8_t row = 0; row < 6; row++)
		{
			for (uint8_t col = 0; col < 6; col++)
			{
				sys[row][col] += q[row] * q[col];
			}
			sys[row][6] += q[row];
		}
	}
	float sol[6];
	if (!linear_solve(sys, 6, sol))
	{
		return 0;
	}
	if (sol[0] <= 0.0f || sol[1] <= 0.0f || sol[2] <= 0.0f)
	{
		return 0;
	}

	float vx = -sol[3] / (2.0f * sol[0]);
	float vy = -sol[4] / (2.0f * sol[1]);
	float vz = -sol[5] / (2.0f * sol[2]);
	float g = 1.0f + sol[3]*sol[3]/(4.0f*sol[0]) +
		sol[4]*sol[4]/(4.0f*sol[1]) + sol[5]*sol[5]/(4.0f*sol[2]);
	float rx = sqrtf(g / sol[0]);
	float ry = sqrtf(g / sol[1]);
	float rz = sqrtf(g / sol[2]);
	float mean_radius = sqrtf(rx * ry * rz);
	if (rx/ry > 1.4f || ry/rx > 1.4f || rx/rz > 1.4f || rz/rx > 1.4f)
	{
		return 0;
	}
	offset[0] = vx * 256.0f;
	offset[1] = vy * 256.0f;
	offset[2] = vz * 256.0f;
	scale[0] = mean_radius / rx;
	scale[1] = mean_radius / ry;
	scale[2] = mean_radius / rz;

	float err = 0.0f;
	for (uint8_t i = 0; i < CAL_BIN_COUNT; i++)
	{
		if (bins[i].age == 0)
		{
			continue;
		}
		float dx = (bins[i].v[0] - offset[0]) / rx;
		float dy = (bins[i].v[1] - offset[1]) / ry;
		float dz = (bins[i].v[2] - offset[2]) / rz;
		err += fabsf(sqrtf(dx*dx + dy*dy + dz*dz) - 256.0f);
	}
	*fit_error = err / (count * 256.0f);
	return 1;
}



void init_compass(void)
{
	compass_availability = COMPASS_IS_NOT_AVAILABLE;

	if (init_accelerometer() == 1)
	{
		acc_availaility = 1;
	}

	if (init_magnetometer() == 1)
	{
		mag_availaility = 1;
	}

	if ((acc_availaility == 1) && (mag_availaility == 1))
	{
		compass_availability = COMPASS_IS_AVAILABLE;
	}
	else
	{
		compass_availability = COMPASS_IS_NOT_AVAILABLE;
	}

	p_acceleration = get_acceleration();
	p_magnetic_field = get_magnetic_field();
	p_gps_num = get_gps_num();
	p_settings = get_settings();
	memset(mag_bins, 0, sizeof(mag_bins));
	memset(acc_bins, 0, sizeof(acc_bins));
	mag_fit_last = get_uptime_cntr();
	acc_fit_last = mag_fit_last;
	last_save_time = mag_fit_last;
	calibration_dirty = 0;
	invalid_since = 0;
	last_valid = 0;
}



void start_compass(void)
{
	if (compass_availability == COMPASS_IS_AVAILABLE)
	{
		sensors_mark_as_first_run();
		start_magnetometer();
		timer4_start();
	}
}



void stop_compass(void)
{
	if (compass_availability == COMPASS_IS_AVAILABLE)
	{
		timer4_stop();
		stop_magnetometer();
		gps_course = 0;
		north_ready = 0;
	}
	uint32_t now = get_uptime_cntr();
	if (calibration_dirty && ((now - last_save_time) >= 600))
	{
		settings_save(p_settings);
		last_save_time = now;
		calibration_dirty = 0;
	}
}



uint8_t read_compass(void)
{
	read_accel();
	uint32_t now = get_uptime_cntr();

	const int16_t *acc_raw = get_acc_raw();
	float acc_bin_v[3] = {
		(float)acc_raw[0] - p_settings->acc_offset[0],
		(float)acc_raw[1] - p_settings->acc_offset[1],
		(float)acc_raw[2] - p_settings->acc_offset[2]
	};
	feed_bin(acc_bins, acc_bin_v, now);
	if ((now - acc_fit_last) >= 5)
	{
		acc_fit_last = now;
		uint8_t count = count_bins(acc_bins);
		float offset[3], radius, err;
		if (count >= 8 && fit_sphere(acc_bins, offset, &radius, &err))
		{
			if (radius >= 950.0f && radius <= 1050.0f && err < 0.020f)
			{
				uint8_t quality = (count >= 16) ? 2 : 1;
				if (quality >= p_settings->acc_cal_quality)
				{
					p_settings->acc_offset[0] = (int16_t)offset[0];
					p_settings->acc_offset[1] = (int16_t)offset[1];
					p_settings->acc_offset[2] = (int16_t)offset[2];
					p_settings->acc_cal_quality = quality;
					calibration_dirty = 1;
				}
			}
		}
	}

	if (compass_availability != COMPASS_IS_AVAILABLE)
	{
		if (p_gps_num->speed > GPS_SPEED_THRS)
		{
			north = p_gps_num->course * deg_to_rad;
			gps_course = 1;
			north_ready = 1;
			return 1;
		}
		north_ready = 0;
		return last_valid;
	}

	if (!read_magn())
	{
		if (invalid_since == 0)
		{
			invalid_since = now;
		}
		if ((now - invalid_since) >= 1)
		{
			if (p_gps_num->speed > GPS_SPEED_THRS)
			{
				north = p_gps_num->course * deg_to_rad;
				gps_course = 1;
				north_ready = 1;
				return 1;
			}
			north_ready = 0;
			return last_valid;
		}
		return last_valid;
	}

	const int16_t *mag_raw = get_mag_raw();
	float mag_value[3] = {
		(float)mag_raw[0],
		(float)mag_raw[1],
		(float)mag_raw[2] * MAG_Z_GAIN
	};
	float mag_sample[3] = {
		mag_value[0] - p_settings->magn_offset[0],
		mag_value[1] - p_settings->magn_offset[1],
		mag_value[2] - p_settings->magn_offset[2]
	};
	mag_sample[0] *= p_settings->magn_scale[0].as_float;
	mag_sample[1] *= p_settings->magn_scale[1].as_float;
	mag_sample[2] *= p_settings->magn_scale[2].as_float;
	feed_bin(mag_bins, mag_value, now);

	if ((now - mag_fit_last) >= 2)
	{
		mag_fit_last = now;
		uint8_t count = count_bins(mag_bins);
		float offset[3], scale[3], err;
		uint8_t fitted = 0;
		uint8_t quality = 0;
		float radius = 0.0f;
		if (count >= 18 && fit_ellipsoid(mag_bins, offset, scale, &err))
		{
			fitted = 1;
			quality = (err < 0.025f) ? 3 : 2;
		}
		if (!fitted && fit_sphere(mag_bins, offset, &radius, &err))
		{
			if (radius >= 90.0f && radius <= 315.0f && err < 0.060f)
			{
				fitted = 1;
				scale[0] = 1.0f;
				scale[1] = 1.0f;
				scale[2] = 1.0f;
				quality = (err < 0.040f && count >= 12) ? 2 : 1;
			}
		}
		if (fitted && err < p_settings->magn_fit_err / 1000.0f)
		{
			p_settings->magn_offset[0] = (int16_t)offset[0];
			p_settings->magn_offset[1] = (int16_t)offset[1];
			p_settings->magn_offset[2] = (int16_t)offset[2];
			p_settings->magn_scale[0].as_float = scale[0];
			p_settings->magn_scale[1].as_float = scale[1];
			p_settings->magn_scale[2].as_float = scale[2];
			p_settings->magn_field_b = (int16_t)radius;
			p_settings->magn_fit_err = (uint16_t)(err * 1000.0f);
			if (quality > p_settings->magn_cal_quality)
			{
				p_settings->magn_cal_quality = quality;
			}
			calibration_dirty = 1;
		}
	}

	float ax = (float)p_acceleration->acc_x.as_integer - p_settings->acc_offset[0];
	float ay = (float)p_acceleration->acc_y.as_integer - p_settings->acc_offset[1];
	float az = (float)p_acceleration->acc_z.as_integer - p_settings->acc_offset[2];
	float acc_norm = sqrtf(ax*ax + ay*ay + az*az);
	if (acc_norm < 1.0f)
	{
		acc_norm = 1.0f;
	}
	uint8_t mag_valid = p_settings->magn_cal_quality >= 1;
	uint8_t acc_valid = acc_norm >= 750.0f && acc_norm <= 1250.0f;
	uint8_t no_vertical_y = fabsf(ay / acc_norm) < 0.966f;

	if (mag_valid && acc_valid && no_vertical_y)
	{
		float ex = mag_sample[1]*az - mag_sample[2]*ay;
		float ey = mag_sample[2]*ax - mag_sample[0]*az;
		float ez = mag_sample[0]*ay - mag_sample[1]*ax;
		float ny = az*ex - ax*ez;
		float mag_heading = atan2f(acc_norm*ey, ny);
		float declination = p_settings->mag_declination * (PI_F / 1800.0f);
		float candidate = wrap_pi(mag_heading + declination);

		if (p_gps_num->speed > 5.0f && p_gps_num->status == GPS_DATA_VALID)
		{
			float gps_heading = p_gps_num->course * (float)deg_to_rad;
			float measured_declination = wrap_pi(gps_heading - mag_heading);
			int16_t decl_tenths = (int16_t)(measured_declination * 1800.0f / PI_F);
			int16_t old_declination = p_settings->mag_declination;
			p_settings->mag_declination = (int16_t)(0.9f * old_declination + 0.1f * decl_tenths);
			if (absv(old_declination - p_settings->mag_declination) > 1)
			{
				calibration_dirty = 1;
			}
			declination = p_settings->mag_declination * (PI_F / 1800.0f);
			candidate = wrap_pi(mag_heading + declination);
		}

		invalid_since = 0;
		north = candidate;
		gps_course = 0;
		north_ready = 1;
		last_valid = 1;
		return 1;
	}

	if (invalid_since == 0)
	{
		invalid_since = now;
	}
	if ((now - invalid_since) < 1)
	{
		return last_valid;
	}
	if (p_gps_num->speed > GPS_SPEED_THRS)
	{
		north = p_gps_num->course * deg_to_rad;
		gps_course = 1;
		north_ready = 1;
		return 1;
	}
	north_ready = 0;
	return last_valid;
}



uint8_t is_north_ready(void)
{
	return north_ready;
}



uint8_t is_gps_course(void)
{
	return gps_course;
}



float get_north(void)
{
	return north;
}






uint8_t get_acc_availability(void)
{
	return acc_availaility;
}



uint8_t get_mag_availability(void)
{
	return mag_availaility;
}



uint8_t get_compass_availability(void)
{
	return compass_availability;
}




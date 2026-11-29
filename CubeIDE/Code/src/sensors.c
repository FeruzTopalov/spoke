/*
    SPOKE

    file: sensors.c
*/



#include "stm32f10x.h"
#include "i2c.h"
#include "sensors.h"
#include "lsm303dlhc.h"



#define ACC_HORIZ_THRS	(900)	//threshold value for Z axis when checking horizontality
#define ACC_KALMAN_K 	(0.15)	//Kalman filter coefficient for accelerometer
#define MAG_KALMAN_K 	(0.4)	//Kalman filter coefficient for magnetometer



struct acc_data acceleration;
struct mag_data magnetic_field;

static int16_t acc_raw[3];
static int16_t mag_raw[3];

float acc_k = ACC_KALMAN_K;
float mag_k = MAG_KALMAN_K;


uint8_t acc_first_run = 0;	//flags to indicate first run in order to properly initialize previous sensor value for Kalman filtering
uint8_t mag_first_run = 0;



uint8_t init_accelerometer(void)	//always enabled for movement detection
{
	if (i2c_poll(LSM303_ADDR_ACC))
	{
		i2c_write(LSM303_ADDR_ACC, LSM303_REG_ACC_CTRL_REG2_A, LSM303_ACC_CTRL_REG2_A__HPF);
		i2c_write(LSM303_ADDR_ACC, LSM303_REG_ACC_CTRL_REG3_A, LSM303_ACC_CTRL_REG3_A__I1_AOI1);
		i2c_write(LSM303_ADDR_ACC, LSM303_REG_ACC_CTRL_REG4_A, LSM303_ACC_CTRL_REG4_A__FS2G_HR);
		i2c_write(LSM303_ADDR_ACC, LSM303_REG_ACC_CTRL_REG6_A, LSM303_ACC_CTRL_REG6_A__H_LACTIVE);
		i2c_write(LSM303_ADDR_ACC, LSM303_REG_ACC_INT1_CFG_A, LSM303_ACC_INT1_CFG_A__MOVEMENT_HIGH_XYZ);
		i2c_write(LSM303_ADDR_ACC, LSM303_REG_ACC_INT1_THS_A, LSM303_ACC_INT1_THS_A);
		i2c_write(LSM303_ADDR_ACC, LSM303_REG_ACC_CTRL_REG1_A, LSM303_ACC_CTRL_REG1_A__100ODR_NORM_XYZ);

		return 1;
	}
	else
	{
		return 0;
	}
}



uint8_t init_magnetometer(void)	//enabled only when compass is needed (in navigation and calibration menus)
{
	if (i2c_poll(LSM303_ADDR_MAG))
	{
		i2c_write(LSM303_ADDR_MAG, LSM303_REG_MAG_CRA_REG_M, LSM303_MAG_CRA_REG_M__75HZ);
		i2c_write(LSM303_ADDR_MAG, LSM303_REG_MAG_CRB_REG_M, LSM303_MAG_CRB_REG_M__40GS);
		i2c_write(LSM303_ADDR_MAG, LSM303_REG_MAG_MR_REG_M, LSM303_MAG_MR_REG_M__SLEEP);
		return 1;
	}
	else
	{
		return 0;
	}
}



void start_magnetometer(void)
{
	i2c_write(LSM303_ADDR_MAG, LSM303_REG_MAG_MR_REG_M, LSM303_MAG_MR_REG_M__CONT);
}



void stop_magnetometer(void)
{
	i2c_write(LSM303_ADDR_MAG, LSM303_REG_MAG_MR_REG_M, LSM303_MAG_MR_REG_M__SLEEP);
}



void read_accel(void)
{
	int16_t acc_prev[3];
	uint8_t buf[6];

	acc_prev[0] = acceleration.acc_x.as_integer;
	acc_prev[1] = acceleration.acc_y.as_integer;
	acc_prev[2] = acceleration.acc_z.as_integer;

	i2c_read_multiple(LSM303_ADDR_ACC, LSM303_REG_ACC_OUT_X_L_A, 6, buf);

	acceleration.acc_x.as_array[0] = buf[0];
	acceleration.acc_x.as_array[1] = buf[1];
	acceleration.acc_y.as_array[0] = buf[2];
	acceleration.acc_y.as_array[1] = buf[3];
	acceleration.acc_z.as_array[0] = buf[4];
	acceleration.acc_z.as_array[1] = buf[5];

	acceleration.acc_x.as_integer /= 16;
	acceleration.acc_y.as_integer /= 16;
	acceleration.acc_z.as_integer /= 16;
	acceleration.acc_y.as_integer *= -1;
	acceleration.acc_z.as_integer *= -1;

	acc_raw[0] = acceleration.acc_x.as_integer;
	acc_raw[1] = acceleration.acc_y.as_integer;
	acc_raw[2] = acceleration.acc_z.as_integer;

	if (acc_first_run == 1)
	{
		acc_first_run = 0;
	}
	else
	{
		acceleration.acc_x.as_integer = (int16_t)(acc_k * acceleration.acc_x.as_integer + (1.0f - acc_k) * acc_prev[0]);
		acceleration.acc_y.as_integer = (int16_t)(acc_k * acceleration.acc_y.as_integer + (1.0f - acc_k) * acc_prev[1]);
		acceleration.acc_z.as_integer = (int16_t)(acc_k * acceleration.acc_z.as_integer + (1.0f - acc_k) * acc_prev[2]);
	}
}



uint8_t read_magn(void)
{
	int16_t mag_prev[3];
	uint8_t buf[6];

	mag_prev[0] = magnetic_field.mag_x.as_integer;
	mag_prev[1] = magnetic_field.mag_y.as_integer;
	mag_prev[2] = magnetic_field.mag_z.as_integer;

	i2c_read_multiple(LSM303_ADDR_MAG, LSM303_REG_MAG_OUT_X_H_M, 6, buf);

	magnetic_field.mag_x.as_array[1] = buf[0];
	magnetic_field.mag_x.as_array[0] = buf[1];
	magnetic_field.mag_z.as_array[1] = buf[2];
	magnetic_field.mag_z.as_array[0] = buf[3];
	magnetic_field.mag_y.as_array[1] = buf[4];
	magnetic_field.mag_y.as_array[0] = buf[5];

	magnetic_field.mag_z.as_integer *= -1;
	magnetic_field.mag_y.as_integer *= -1;

	mag_raw[0] = magnetic_field.mag_x.as_integer;
	mag_raw[1] = magnetic_field.mag_y.as_integer;
	mag_raw[2] = magnetic_field.mag_z.as_integer;

	if ((mag_raw[0] == -4096) || (mag_raw[1] == -4096) || (mag_raw[2] == -4096))
	{
		return 0;
	}

	if (mag_first_run == 1)
	{
		mag_first_run = 0;
	}
	else
	{
		magnetic_field.mag_x.as_integer = (int16_t)(mag_k * magnetic_field.mag_x.as_integer + (1.0f - mag_k) * mag_prev[0]);
		magnetic_field.mag_y.as_integer = (int16_t)(mag_k * magnetic_field.mag_y.as_integer + (1.0f - mag_k) * mag_prev[1]);
		magnetic_field.mag_z.as_integer = (int16_t)(mag_k * magnetic_field.mag_z.as_integer + (1.0f - mag_k) * mag_prev[2]);
	}

	return 1;
}



void sensors_mark_as_first_run(void)
{
	acc_first_run = 1;
	mag_first_run = 1;
}



struct acc_data *get_acceleration(void)
{
	return &acceleration;
}



struct mag_data *get_magnetic_field(void)
{
	return &magnetic_field;
}



const int16_t *get_acc_raw(void)
{
	return acc_raw;
}



const int16_t *get_mag_raw(void)
{
	return mag_raw;
}

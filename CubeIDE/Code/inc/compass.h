/*
	SPOKE

    file: compass.h
*/



#ifndef COMPASS_HEADER
#define COMPASS_HEADER

#define COMPASS_IS_NOT_AVAILABLE	(0)
#define COMPASS_IS_AVAILABLE		(1)

void init_compass(void);
void start_compass(void);
void stop_compass(void);
uint8_t read_compass(void);
uint8_t is_north_ready(void);
uint8_t is_gps_course(void);
float get_north(void);
uint8_t get_acc_availability(void);
uint8_t get_mag_availability(void);
uint8_t get_compass_availability(void);

#endif /*COMPASS_HEADER*/

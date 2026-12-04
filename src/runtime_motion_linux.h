/* Linux motion source for controllers SDL3 exposes no sensors for (the PS3 SIXAXIS / DualShock 3).
 * See runtime_motion_linux.c. */
#ifndef BB_RUNTIME_MOTION_LINUX_H
#define BB_RUNTIME_MOTION_LINUX_H
#include <stdint.h>

/* 1 when the pad is a PS3 SIXAXIS/DualShock 3 (USB 054c:0268), whose accelerometer this reads. */
int runtime_motion_linux_wanted(uint16_t vendor, uint16_t product);
/* Find and open its hidraw node (serial may be NULL/empty; it tells identical pads apart). 1 when ready. */
int runtime_motion_linux_open(uint32_t instance, uint16_t vendor, uint16_t product, const char *serial);
/* Close the node for this SDL joystick instance. */
void runtime_motion_linux_close(uint32_t instance);
/* Latest sample: accel m/s^2 in SDL's axes (held level: (0,+1,0)); gyro rad/s (the DS3's is unusable: zero).
 * 1 when the device is open. */
int runtime_motion_linux_sample(uint32_t instance, float accel_ms2[3], float gyro_rads[3]);

#endif

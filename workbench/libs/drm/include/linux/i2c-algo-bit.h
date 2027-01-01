/*
    Copyright 2009-2027, The AROS Development Team. All rights reserved.
*/

#ifndef _LINUX_I2C_ALGO_BIT_H_
#define _LINUX_I2C_ALGO_BIT_H_

#include <linux/i2c.h>

struct i2c_algo_bit_data {
    void *data;
    void (*setsda)(void *data, int state);
    void (*setscl)(void *data, int state);
    int  (*getsda)(void *data);
    int  (*getscl)(void *data);
    int  (*pre_xfer)(struct i2c_adapter *);
    void (*post_xfer)(struct i2c_adapter *);
    int udelay;
    int timeout;
    bool can_do_atomic;
};
#ifdef __DRM_LIBRARY__
extern const struct i2c_algorithm i2c_bit_algo;
#else
const struct i2c_algorithm *__drm_data_i2c_bit_algo(void);
#define i2c_bit_algo (*__drm_data_i2c_bit_algo())
#endif
int i2c_bit_add_bus(struct i2c_adapter *adap);
int i2c_bit_add_numbered_bus(struct i2c_adapter *adap);

#endif /* _LINUX_I2C_ALGO_BIT_H_ */

/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
*/

#ifndef _DRM_AROS_I2C_
#define _DRM_AROS_I2C_

/*
    The i2c bus class of drm.library: the hidd.i2c bus driver that bit-bangs
    an i2c_adapter registered with i2c_bit_add_bus() through the adapter's
    i2c_algo_bit_data callbacks.
*/

#define CLID_Hidd_I2C_DRM           "hidd.i2c.drm"
#define IID_Hidd_I2C_DRM            "hidd.i2c.drm"

#define HiddI2CDRMAttrBase          __IHidd_I2C_DRM

enum
{
    aoHidd_I2C_DRM_Adapter,         /* [I..] The i2c_adapter object */

    num_Hidd_I2C_DRM_Attrs
};

#define aHidd_I2C_DRM_Adapter       (HiddI2CDRMAttrBase + aoHidd_I2C_DRM_Adapter)

#endif /* _DRM_AROS_I2C_ */

#ifndef HIDD_CAMERASENSOR_H
#define HIDD_CAMERASENSOR_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Image sensors behind a camera receiver. A sensor class is a subclass
    of hidd.camera.sensor: its New() takes aHidd_CameraSensor_I2CBus,
    looks for its chip there and fails if it is not found. The receiver
    (unicam.device and the like) powers the sensor, picks a mode with
    GetMode() and SetMode(), starts the stream with Start() and passes the
    controls of <hardware/bcm2708_video.h> (VIDEO_CID_*) through
    Set/Get/QueryControl(). Controls follow the mode set, before Start().
*/

#include <exec/types.h>
#include <oop/oop.h>

#define CLID_Hidd_CameraSensor  "hidd.camera.sensor"
#define IID_Hidd_CameraSensor   "hidd.camera.sensor"

/* One output mode */
struct CameraSensorMode
{
    ULONG width;
    ULONG height;
    ULONG pixelformat;          /* VIDEO_PIX_FMT_*, Bayer order at the current flips */
    ULONG datatype;             /* CSI-2 data type, 0x2B for RAW10 */
    ULONG pixelrate;            /* Hz */
    ULONG linelength;           /* pixel clocks per line, blanking included */
    ULONG minvblank;            /* lines */
    ULONG defvblank;
    ULONG linkfreq;             /* Hz, the CSI-2 clock lane */
    ULONG reserved[4];
};

#include <interface/Hidd_CameraSensor.h>

#endif /* HIDD_CAMERASENSOR_H */

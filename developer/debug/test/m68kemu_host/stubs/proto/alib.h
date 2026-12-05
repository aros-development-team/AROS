/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/
#pragma once

struct IORequest;
#ifdef __cplusplus
extern "C"
#endif
void BeginIO(struct IORequest *io);

#pragma once
#include <math.h>
#include <stdint.h>

/* Host gamepad axes to the guest's 0..255 pad bytes. */
#define CFB_STICK_DEADZONE 0.10f
#define CFB_TRIGGER_PRESS 30 /* above it the guest sees L2/R2 pressed */

static inline uint8_t cfb_stick_axis(int16_t v) {
    float f=(float)v/32767.f;
    if (f>1) f=1;
    if (f<-1) f=-1;
    f=fabsf(f)<=CFB_STICK_DEADZONE ? 0.f : (f>0 ? f-CFB_STICK_DEADZONE : f+CFB_STICK_DEADZONE)/(1.f-CFB_STICK_DEADZONE);
    int x=(int)lroundf(f*127.5f+127.5f);
    return (uint8_t)(x<0 ? 0 : x>255 ? 255 : x);
}
static inline uint8_t cfb_trigger_axis(int16_t v) { int x=v>>7; return (uint8_t)(x<0 ? 0 : x>255 ? 255 : x); }

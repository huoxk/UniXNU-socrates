// SPDX-License-Identifier: GPL-3.0-or-later
// BrightnessSystemInternal's DisplayBrightnessAuto is the preference.
// DisplayAutoBrightnessStatus is a transient power notification, not a toggle.
#import <mach/mach.h>
extern CFMutableDictionaryRef IOServiceMatching(const char *);
extern mach_port_t IOServiceGetMatchingService(mach_port_t,CFDictionaryRef);
extern kern_return_t IOObjectRelease(mach_port_t);
extern kern_return_t IORegistryEntrySetCFProperty(mach_port_t,CFStringRef,CFTypeRef);

static NSString *const socModeKey=@"SocAutoBrightness";
static NSString *const socHintKey=@"SocManualSlider";
static NSString *socExtractCommand(id prop,NSString *key,unsigned *out) {
    if([key isEqualToString:@"DisplayBrightnessAuto"]) {
        if(![prop isKindOfClass:NSNumber.class]) return nil;
        double v=[prop doubleValue];
        if(v!=0 && v!=1) return nil;
        *out=(unsigned)v;
        return socModeKey;
    }
    if([key isEqualToString:@"DisplayBrightness"] && [prop isKindOfClass:NSDictionary.class]) {
        id v=[prop objectForKey:@"Brightness"];
        if(![v isKindOfClass:NSNumber.class] || CFGetTypeID((__bridge CFTypeRef)v)==CFBooleanGetTypeID()) return nil;
        double level=[v doubleValue];
        if(!(level>=0 && level<=1)) return nil;
        *out=(unsigned)(level*65536.+0.5);
        return socHintKey;
    }
    return nil;
}
#ifndef SOC_LIGHT_TEST
static dispatch_queue_t socLightQueue;
#endif
#include "Persist.inc"
#ifndef SOC_LIGHT_TEST
static unsigned socSliderSequence;
// Match the dictionary used by the 24A446 ambient-light-sensor query.
// No override, persistent cache edit or ad-hoc default capability.
static void socCheckLight(void) {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,12*NSEC_PER_SEC),socLightQueue,^{
        @autoreleasepool {
            NSDictionary *match=@{@"IOPropertyMatch":@{@"PrimaryUsagePage":@0xff00,@"PrimaryUsage":@4}};
            mach_port_t found=IOServiceGetMatchingService(MACH_PORT_NULL,(__bridge_retained CFDictionaryRef)match);
            unsigned verdict=found?1:0;
            if(found) IOObjectRelease(found);
            CFMutableDictionaryRef m=IOServiceMatching("AppleARMBacklight");
            mach_port_t bl=m?IOServiceGetMatchingService(MACH_PORT_NULL,m):MACH_PORT_NULL;
            kern_return_t rc=KERN_FAILURE;
            if(bl) {
                rc=IORegistryEntrySetCFProperty(bl,CFSTR("SocAlsMatch"),(__bridge CFTypeRef)@(verdict));
                IOObjectRelease(bl);
            }
            NSLog(@"[SocratesLight] ALS match=%u rc=%x",verdict,(unsigned)rc);
        }
    });
}
static void socForward(id prop,NSString *key) {
    unsigned value=0;
    NSString *name=socExtractCommand(prop,key,&value);
    if(!name || !socLightQueue) return;
    BOOL hint=(name==socHintKey);
    unsigned seq=hint ? __atomic_add_fetch(&socSliderSequence,1u,__ATOMIC_RELAXED) : 0;
    uint64_t started=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    // No IOKit calls while inside CoreBrightness or a display server lock.
    dispatch_async(socLightQueue,^{
        @autoreleasepool {
            static mach_port_t service;
            static unsigned errors;
            if(hint && seq!=__atomic_load_n(&socSliderSequence,__ATOMIC_RELAXED)) return;
            if(!service) {
                CFMutableDictionaryRef m=IOServiceMatching("AppleARMBacklight");
                if(m) service=IOServiceGetMatchingService(MACH_PORT_NULL,m);
            }
            if(hint && clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)-started>40000000ull) return;
            kern_return_t rc=KERN_FAILURE;
            if(service) {
                rc=IORegistryEntrySetCFProperty(service,(__bridge CFStringRef)name,(__bridge CFTypeRef)@(value));
                if(rc!=KERN_SUCCESS) {IOObjectRelease(service);service=MACH_PORT_NULL;}
            }
            if(!rc) socCacheAfterChange();
            if(!hint || (rc && errors++<3)) NSLog(@"[SocratesLight] %@=%u rc=%x",name,value,(unsigned)rc);
        }
    });
}
#endif

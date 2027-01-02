// Store the committed manual panel value in backboardd's own preferences.
// The native DisplayBrightnessAuto preference remains the only mode owner.
static unsigned socCacheValue(unsigned v) {
    return v>=40 && v<=2047 ? 0x53000000u|((2047u-v)<<11)|v : 0;
}
static unsigned socCacheDecode(unsigned word) {
    return word && socCacheValue(word&2047u)==word ? word&2047u : 0;
}
#ifndef SOC_LIGHT_TEST
extern CFTypeRef IORegistryEntryCreateCFProperty(mach_port_t,CFStringRef,CFAllocatorRef,uint32_t);
static NSString *const socCacheKey=@"SocratesManualPanelLevelV1";
static unsigned socEpoch;
static mach_port_t socPanel(void) {
    CFMutableDictionaryRef m=IOServiceMatching("AppleARMBacklight");
    return m?IOServiceGetMatchingService(MACH_PORT_NULL,m):MACH_PORT_NULL;
}
static void socRestorePreference(unsigned attempt) {
    @autoreleasepool {
        NSUserDefaults *defaults=NSUserDefaults.standardUserDefaults;
        unsigned dbv=socCacheDecode((unsigned)[defaults integerForKey:socCacheKey]);
        if(!dbv) return;
        mach_port_t panel=socPanel();
        kern_return_t rc=KERN_FAILURE;
        if(panel) {
            rc=IORegistryEntrySetCFProperty(panel,CFSTR("SocRestoreLevel"),(__bridge CFTypeRef)@(dbv));
            IOObjectRelease(panel);
        }
        if(rc && attempt<10)
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW,250*NSEC_PER_MSEC),socLightQueue,^{socRestorePreference(attempt+1);});
        else NSLog(@"[SocratesLight] restored manual=%u status=%x",dbv,(unsigned)rc);
    }
}
static void socCacheAfterChange(void) {
    const unsigned epoch=++socEpoch;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,900*NSEC_PER_MSEC),socLightQueue,^{
        @autoreleasepool {
            if(epoch!=socEpoch) return;
            mach_port_t panel=socPanel();
            if(!panel) return;
            NSData *data=CFBridgingRelease(IORegistryEntryCreateCFProperty(panel,CFSTR("SocratesBrightness"),NULL,0));
            IOObjectRelease(panel);
            uint32_t state[13];
            if(![data isKindOfClass:NSData.class] || data.length!=sizeof state) return;
            [data getBytes:state length:sizeof state];
            if(state[0]!=0x53424c32u || state[11] || !state[10]) return;
            const unsigned word=socCacheValue(state[6]);
            NSUserDefaults *defaults=NSUserDefaults.standardUserDefaults;
            if(!word || (unsigned)[defaults integerForKey:socCacheKey]==word) return;
            [defaults setInteger:word forKey:socCacheKey];
            NSLog(@"[SocratesLight] cached manual=%u",state[6]);
        }
    });
}
#endif

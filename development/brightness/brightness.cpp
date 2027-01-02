#include <cassert>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include "Brightness.h"
#include "restore-im.h"
#include "QcomQshAls.h"
static constexpr unsigned kMaxLevel=2047;
static unsigned soc_saved_off, soc_user_dbv, soc_saved_dbv, gUiEpoch, gDisplayBlanked, native_legacy_panel_off, socrates_springboard_ready;
static uint64_t gRequest, gLuxPending, clock_ms;
static int native_backlight_stats[16], native_als_stats[16], notes;
static uint64_t sheng_als_now_ms() {return clock_ms;}
void sheng_als_notify_manual(int32_t) {++notes;assert(false);}
static bool live=true;
static bool displayLive() {return live;}
static void bump(int i) {++native_backlight_stats[i];}
struct OSObject {};
struct IOTimerEventSource {unsigned delay=0; void setTimeoutMS(unsigned t) {delay=t;}};
struct DsiWriter {};
struct Panel {
    bool failed=false;
    int rc=0;
    std::vector<unsigned> sent;
    int send(DsiWriter&,unsigned v) {
        assert(!gDisplayBlanked && !native_legacy_panel_off && live);
        assert(v>=8 && v<=2047);
        if (!rc) sent.push_back(v);
        return rc;
    }
};
// No rear sensor in the host fixture unless a test provides a sample.
static uint32_t rearFrame[7];
static int soc_aux_read(unsigned i,uint32_t *out) {
    assert(i==4);
    memcpy(out,rearFrame,sizeof rearFrame);
    return rearFrame[0]!=0;
}
struct ShengBacklight : OSObject {
    Panel panel;
    IOTimerEventSource timer, *request=&timer;
    SocBrightness info{};
    unsigned published=0;
    void publish(unsigned v) {published=v;}
    void setProperty(const char *key, SocBrightness *v, size_t len) {
        assert(!strcmp(key,"SocratesBrightness") && len==sizeof info);
        info=*v;
    }
    void setProperty(const char *key, unsigned *v, size_t len) {
        if(!strcmp(key,"SocBootBrightness")) {assert(len==24 && v[3]==soc_saved_dbv);return;}
        if(!strcmp(key,"SocDualLight")) {assert(len==12);return;}
        if(!strcmp(key,"SocSliderRecovery")) {assert(len==12 && v[1]==skippedNarrow);return;}
        if(!strcmp(key,"SocBrightnessBridge")) {assert(len==16 && v[2]==hintCount && v[3]==assists);return;}
        if(!strcmp(key,"SocBrightnessRequests")) {assert(len==36 && v[4]==firstRise.blocked);return;}
        if(!strcmp(key,"SocAmbientFilter")) {assert(len==20 && v[3]==transitions);return;}
        assert(!strcmp(key,"SocManualBrightness") && len==20);
        assert(v[0]==lastRaw && v[1]==manualCount && v[4]==resumed);
    }
    #include "Driver.inc"
    void run(uint64_t now) {clock_ms=now; requestFired(this,&timer);}
    void set(unsigned v,uint64_t now) {
        if (!v || gDisplayBlanked) return;
        gRequest=(1ull<<63)|(uint64_t(gUiEpoch)<<16)|v;
        run(now);
    }
    void power(bool on,uint64_t now) {
        if(gDisplayBlanked==unsigned(on)) {++gUiEpoch; gDisplayBlanked=!on; gLuxPending=0;}
        run(now);
    }
    void drag(unsigned v,uint64_t now) {
        gRequest=(3ull<<62)|(uint64_t(gUiEpoch)<<16)|v;
        run(now);
    }
    ShengAlsController sensor{};
    bool sensorReady=false;
    void sample(unsigned mlux,uint64_t now) {
        if(!sensorReady) {sheng_als_ctrl_init(&sensor); sensorReady=true;}
        ++native_als_stats[6]; native_als_stats[8]=mlux;
        int32_t fixed=0;
        // Match the existing socrates ON_CHANGE adjustment in E16IL/prepare.py.
        const uint32_t raw=sheng_als_curve_mnits(mlux);
        if(sensor.initialized && (raw*4u<sensor.smoothed_mnits ||
            sensor.smoothed_mnits*4u<raw)) sensor.initialized=0;
        if (sheng_als_ctrl_sample(&sensor,mlux,now,&fixed))
            gLuxPending=(uint64_t(gUiEpoch)<<32)|unsigned(fixed);
        native_als_stats[9]=sensor.smoothed_mnits;
        run(now);
    }
    void lux(unsigned nits,uint64_t now) {
        gLuxPending=(uint64_t(gUiEpoch)<<32)|(nits<<16);
        run(now);
    }
};
static void reset() {
    soc_saved_off=gDisplayBlanked=gUiEpoch=native_legacy_panel_off=soc_saved_dbv=soc_user_dbv=0;
    memset(native_als_stats,0,sizeof native_als_stats);
    notes=0; live=true; gRequest=gLuxPending=0; socrates_springboard_ready=1; native_als_stats[6]=1; native_als_stats[0]=2;
}
static void curves() {
    assert(!socManual(0) && socManual(546)==40 && socManual(2047)==2047);
    for(unsigned i=547;i<=2047;i++) assert(socManual(i)>socManual(i-1));
    printf("PASS manual DBV 546 -> %u, 682 -> %u, 2047 -> %u\n",socManual(546),socManual(682),socManual(2047));
    unsigned last=0;
    for (unsigned p=0;p<=100;p++) {
        unsigned i=p==100?7:p*8/100;
        unsigned fixed=(socNits[i]<<16)+(((socNits[i+1]-socNits[i])<<16)*(p*8-100*i))/100;
        unsigned v=socManual(socLevel(int32_t((132<<16)+uint64_t(fixed)*368/500)));
        assert(v>last && v<=2047);
        assert(std::abs(int(socSlider(v))-int(p*65536/100))<165);
        last=v;
    }
    assert(!socLevel(-1) && !socLevel(0) && socLevel(1)==8 && socLevel(INT32_MAX)==2047);
    assert(!socSlider(40) && socSlider(2047)==65536);
    for(unsigned i=41;i<=2047;++i) assert(socSlider(i)>socSlider(i-1));
    for(unsigned x=8;x<=2047;x+=23) for(unsigned y=8;y<=2047;++y) {
        SocRamp ramp; ramp.begin(x,y);
        unsigned prev=x;
        do {
            unsigned v=ramp.next();
            assert(ramp.steps<=96+(2047-8)/20);
            assert(x<=y ? prev<=v && v<=y : y<=v && v<=prev);
            prev=v;
        } while (ramp.advance());
        assert(prev==y);
    }
    puts("PASS simulated anchors, all DBV inverses and monotone ramps");
}
static void persistence() {
    std::string row="#slot 124 t=256s tag=E16IM\n[brightness] user=2047/0 v=1\n";
    for(size_t n=0;n<row.size();n++) assert(!soc_persisted(row.data(),n,124));
    assert(soc_persisted(row.data(),row.size(),124)==2047);
    assert(!soc_persisted(row.data(),row.size(),123));
    row[row.size()-6]='9';
    assert(!soc_persisted(row.data(),row.size(),124));
    row="#slot 125 t=300s\n[brightness] user=546/1501 v=1\n";
    assert(soc_persisted(row.data(),row.size(),125)==40);
    row[row.size()-2]='2';
    assert(soc_persisted(row.data(),row.size(),125)==546);
    row[row.size()-2]='3';
    assert(!soc_persisted(row.data(),row.size(),125));
    row="#slot 125 t=300s\n[brightness] user=546/1501 v=3 a=0/1\n";
    for(size_t n=0;n<row.size();n++) assert(!soc_persisted(row.data(),n,125));
    assert(soc_persisted(row.data(),row.size(),125)==(546|SocOff));
    row[row.size()-2]='0';assert(!soc_persisted(row.data(),row.size(),125));
    row[row.size()-4]='1';assert(soc_persisted(row.data(),row.size(),125)==546);
    puts("PASS v3 enabled/disabled snapshots, v1 migration, v2 identity, corrupt and incomplete snapshots");
    char buf[65536];
    unsigned index,expected;
    if(fgets(buf,sizeof buf,stdin) && sscanf(buf,"%u %u",&index,&expected)==2) {
        size_t n=fread(buf,1,sizeof buf,stdin);
        assert(soc_persisted(buf,n,index)==expected);
        printf("PASS previous snapshot %u DBV %u\n",index,expected);
    }
}
static void runUntil(ShengBacklight &d,unsigned until);
static void resume() {
    reset();
    ShengBacklight d;
    live=false; socrates_springboard_ready=0; soc_saved_dbv=2047;
    d.run(1000); assert(d.panel.sent.empty());
    live=true; d.set(8,2000); d.run(2300); d.run(2900);
    assert(d.restores==3 && d.published==2047 && soc_user_dbv==2047);
    socrates_springboard_ready=1;
    d.run(30000); d.set(8,30100); d.run(30300); d.run(30900);
    d.lux(32,40000);
    assert(d.restores==6 && d.level==2047 && notes==0);
    d.set(8,40080);
    assert(d.target==8 && d.level<2047);
    const auto beforeBlank=d.panel.sent.size();
    d.power(false,40100); d.set(8,40101);
    assert(d.info.blank && soc_user_dbv==2047 && !notes);
    gRequest=(1ull<<63)|(uint64_t(gUiEpoch)<<16)|8;
    native_legacy_panel_off=1; d.power(true,40200); assert(d.panel.sent.size()==beforeBlank);
    native_legacy_panel_off=0; d.run(40250); d.set(8,40251); d.set(2047,40252);
    d.run(40500);d.run(41100);
    assert(d.wakes==1 && d.restores==9 && d.level==2047 && d.info.manual==2047 && !notes);
    d.set(540,43000); runUntil(d,43500);
    assert(soc_user_dbv==540 && !notes);
    d.power(false,45000); d.set(2047,45003); d.power(true,45100);
    d.set(2047,45130);d.run(45400);d.run(46000);
    assert(d.level==540 && d.published==540 && soc_user_dbv==540);
    d.set(2047,48000); d.power(false,48001); d.power(true,48100);
    assert(d.level==2047 && soc_user_dbv==2047);
    puts("PASS cold maximum, late panel, stale requests, transient fade and repeated wakes");
}
static void runUntil(ShengBacklight &d,unsigned until) {
    while(clock_ms<until) {
        uint64_t t=clock_ms+(d.target?8u:100u);
        d.run(t>until?until:t);
    }
}
static void coldStart() {
    reset();ShengBacklight d;
    soc_saved_dbv=564;soc_saved_off=1;
    d.run(100); d.drag(2047,300);
    runUntil(d,3000);
    assert(!d.info.enabled && d.earlyReplays==1 && d.level==564);
    const unsigned n=d.writes;
    d.drag(2047,3200);d.drag(2047,3230);d.drag(938,3270);
    assert(!d.firstRise.raw && d.firstRise.discarded==1);
    assert(d.writes==n && d.level==564 && !d.manualCount);
    d.drag(2047,3400);d.power(false,3420);d.power(true,5000);
    runUntil(d,7800);assert(d.level==564 && !d.firstRise.raw);
    for(auto x:d.panel.sent) assert(x==564);
    d.drag(1400,8100);d.drag(1530,8110);runUntil(d,8350);
    assert(d.level==socManual(1530) && d.firstRise.settled);
    d.drag(2047,8360);runUntil(d,8600);assert(d.level==2047);
    reset();ShengBacklight e;
    soc_saved_dbv=40;e.run(100);runUntil(e,2500);
    e.drag(2047,3000);e.run(3127);assert(e.level==40);
    e.run(3128);assert(e.target==2047);runUntil(e,3400);assert(e.level==2047 && e.manualCount==1 && e.firstRise.accepted==1);
    puts("PASS cold boot stale maximum, isolated pulse, cancellation on blank, drag and single tap");
}
static void autoMode() {
    reset(); ShengBacklight d;
    d.run(1000); d.set(1023,1500); runUntil(d,2000);
    d.sample(10000,2500);runUntil(d,5500);
    assert(d.kind==SocAuto);
    unsigned prev=d.level;
    d.panel.rc=-3; d.run(5516);
    assert(d.level==prev && d.timer.delay==3);
    d.panel.rc=0; d.run(5533);
    for(unsigned i=1;i<=197 && d.target;i++) {
        d.run(5533+i*8); assert(d.level<=prev); prev=d.level;
    }
    assert(d.level==socLevel(30<<16) && d.info.automatic && soc_user_dbv==1023);
    unsigned was=d.level;
    d.set(8,7500); d.power(false,7510); d.power(true,8000);runUntil(d,13000);
    assert(d.level==was && d.info.automatic && !notes);
    d.sample(3000000,13100);runUntil(d,17099);
    assert(!d.target && d.level==was);
    runUntil(d,17300);
    assert(d.appliedAls>15 && d.level>was && d.kind==SocAuto);
    d.set(180,17310);runUntil(d,17900);
    assert(d.level==180 && !d.info.automatic && soc_user_dbv==180 && !notes);
    d.sample(0,18000);runUntil(d,47309);
    assert(!d.target && d.level==180);
    runUntil(d,49700);
    assert(d.level==40 && d.info.automatic && d.resumed==1);
    puts("PASS dimming, DSI retry, wake, manual during ramp, hold >=30s and ON_CHANGE");
}
static void noise() {
    reset();ShengBacklight d;
    d.run(1000);d.sample(23000,3000);runUntil(d,10000);
    assert(d.transitions==1 && d.info.automatic);
    unsigned tx=d.writes;
    for(unsigned i=1;i<=600;i++) {
        unsigned sample=(i%91<6?205000:(i%70<20?0:18000+i%10*1000));
        d.sample(sample,10000+100*i);
    }
    assert(d.writes==tx && d.transitions==1);
    d.sample(0,70100);runUntil(d,78099);
    assert(d.writes==tx);
    runUntil(d,82000);assert(d.level==40 && d.transitions==2);
    d.sample(600000,82100);runUntil(d,86099);
    assert(d.level==40 && !d.target);
    runUntil(d,89000);assert(d.level>980 && d.transitions==3);
    printf("PASS 60s flicker trace: 0 extra writes, sustained dim 8s / bright 4s, final %u\n",d.level);
    d.drag(546,90000);runUntil(d,91700);d.drag(682,92000);runUntil(d,93000);
    runUntil(d,150000);assert(d.level==222 && !d.info.automatic);
    d.sample(220000,150100); runUntil(d,164000);
    assert(d.info.automatic && d.resumed==1);
}
static void manualOnly() {
    reset(); ShengBacklight d;
    d.run(100);d.sample(30000,2000);runUntil(d,10000);
    d.sample(1500000,10100);runUntil(d,14350);
    assert(d.kind==SocAuto && d.target);
    unsigned held=d.level;
    d.setAutomatic(false); d.run(14351);
    assert(!d.info.enabled && !d.target && !d.info.automatic && d.level==held);
    assert(soc_user_dbv==(held|SocOff));
    d.sample(50000,14400);runUntil(d,50000);
    assert(d.level==held);
    d.drag(546,50200);runUntil(d,51000);
    assert(soc_user_dbv==(40|SocOff));
    d.power(false,53000);d.power(true,60000);runUntil(d,65000);
    d.sample(10000000,65600); runUntil(d,100000);
    assert(d.level==40 && d.resumed==0 && !d.info.enabled);
    reset();ShengBacklight b;
    soc_saved_dbv=40;soc_saved_off=1;
    b.run(100);b.sample(250000,3000);runUntil(b,60000);
    assert(b.level==40 && !b.info.enabled && soc_user_dbv==(40|SocOff));
    b.setAutomatic(true);b.run(60200);runUntil(b,65000);
    assert(b.level>500 && b.info.enabled && b.info.automatic && soc_user_dbv==40);
    puts("PASS toggle off mid-ramp, manual control, wake, disabled boot and re-enable");
}
static void toggleReplay() {
    reset(); ShengBacklight d;
    d.run(100);runUntil(d,3200);
    d.setAutomatic(false);d.run(3210);
    d.setAutomatic(true);d.run(3220);
    d.setAutomatic(false);d.run(3230);
    auto physical=[&](uint64_t t, double y) {
        int32_t fixed=int32_t(y*65536+.5);
        uint64_t n=d.compressedMilliNits(fixed);
        gRequest=(3ull<<62)|(n<<48)|(uint64_t(gUiEpoch)<<16)|socLevel(fixed);
        d.run(t);
    };
    auto pair=[&](uint64_t t,unsigned pos,double y) {
        d.noteSlider(pos,t);physical(t+1,y);
    };
    // E16IQ ID 507, followed by an extra physical write. The release
    // notification has no corresponding SyncDBV transaction.
    pair(3400,35607,2.544296);
    unsigned expected=d.target ? d.target : d.level;
    physical(3411,2.544296);d.run(3460);
    d.noteSlider(35607,3476);d.run(3477);runUntil(d,4000);
    printf("54.332%% before duplicate %u after release %u saved %u\n",expected,d.level,d.choice.stable);
    fflush(stdout);
    assert(expected>600 && d.level==expected && d.choice.stable==expected);
    const double pairs[][2]={{0,2.467453},{.125,2.478},{.25,2.493},{.5,2.535},
                             {.75,2.586},{1.,2.635895},{0,2.467453}};
    uint64_t t=4100;
    unsigned count=0;
    for(auto &sample:pairs) {
        double x=sample[0],y=sample[1];
        unsigned pos=unsigned(x*65536+.5);
        if(count%2) {
            physical(t,y);
            d.noteSlider(pos,t+7);d.run(t+8);
        } else pair(t,pos,y);
        const unsigned goal=d.target ? d.target : d.level;
        assert(fabs(double(socSlider(goal))/65536.-x)<.0012);
        unsigned requests=d.manualCount;
        physical(t+10,y);runUntil(d,t+340);
        assert(d.level==goal && d.manualCount==requests);
        t+=350;++count;
    }
    assert(count==sizeof(pairs)/sizeof(*pairs) && d.level==40 && !d.enabled);
    assert(d.skippedNarrow==count && d.rawTimeouts==0);
    // Delayed release on a second physical write, no new transaction at release.
    pair(t,35607,2.544296); runUntil(d,t+500);physical(t+817,2.545);
    d.noteSlider(35725,t+893);d.run(t+928);
    assert(d.level>expected && d.level<680);
    t+=1200;
    // DSI busy during the last frame. Preserve the pending maximum even
    // if the trailing physical write expires while the bus is still busy.
    d.panel.rc=-3;
    pair(t,65536,2.635895);
    physical(t+2,2.635895);d.run(t+104);
    assert(d.choice.preferred==2047 && d.target==2047);
    d.panel.rc=0;d.run(t+121);runUntil(d,t+330);
    assert(d.level==2047 && d.info.error==0);
    const unsigned tx=d.writes;
    uint64_t hold=d.choice.allowAls;
    physical(t+340,2.634);d.run(t+445);
    physical(t+1600,2.635895);d.run(t+1650);
    assert(d.writes==tx && d.level==2047 && d.choice.allowAls==hold);
    d.power(false,t+1700);d.power(true,t+2000);runUntil(d,t+3800);
    assert(d.level==2047 && !d.pairedNits && !d.narrowNits);
    pair(t+4000,0,2.467453);runUntil(d,t+4199);
    assert(d.level==40);
    pair(t+4200,65536,2.635895);
    d.setAutomatic(true);d.run(t+4210);
    assert(d.enabled && !d.pairedNits);
    pair(t+4250,35607,2.544296);physical(t+4260,2.544296);runUntil(d,t+4499);
    assert(d.level==expected && d.enabled);
    d.drag(2047,t+4500);runUntil(d,t+4800);assert(d.level==2047 && !d.pairedNits);
    physical(t+4900,2.467453);d.run(t+4950);runUntil(d,t+5200);
    assert(d.level==40 && d.rawTimeouts==1);
    puts("PASS late release, busy panel, tail suppression, persistence, wake, auto toggle, genuine low request");
    puts("PASS synthetic slider samples, both orders, duplicate writes, minimum endpoint");
}
static void bootAutoPreference() {
    for(unsigned saved : {0u,564u}) {
        reset(); ShengBacklight d;
        socrates_springboard_ready=0;
        d.setAutomatic(false); d.run(100);
        soc_saved_dbv=saved;
        d.setAutomatic(true); d.run(200);
        socrates_springboard_ready=1; d.run(500);
        runUntil(d,2400);d.drag(672,2500);runUntil(d,4000);
        assert(d.level==208 && !d.info.enabled && soc_user_dbv==(208|SocOff));
        d.power(false,4100);d.power(true,5000);
        for(unsigned t=5100;t<100000;t+=100){d.sample(10000000,t);d.run(t);}
        assert(!d.transitions && d.level==208 && !d.info.enabled);
        d.setAutomatic(true);d.run(100100);runUntil(d,110000);
        assert(d.info.enabled && d.level>208);
    }
    puts("PASS early auto-off, late restore, wake, manual slider and explicit re-enable");
}
static void bootRestore() {
    reset(); ShengBacklight u; socrates_springboard_ready=0;
    u.setAutomatic(false); u.restoreRequest=564; u.run(50);
    assert(u.level==564 && u.bootSource==2 && !u.enabled);
    socrates_springboard_ready=1; u.run(500);u.drag(2047,600);runUntil(u,2300);
    assert(u.level==564 && !u.transitions);
    u.set(830,3000);runUntil(u,3600);u.restoreRequest=564;u.run(3700);
    assert(u.level==830);
    reset(); ShengBacklight v; v.restoreRequest=2047;v.run(100);
    for(unsigned t=200;t<=9000;t+=8) v.sample(2000,t);
    assert(v.enabled && v.level<2047 && v.transitions==1);
    unsigned dim=v.level;
    rearFrame[0]=1;rearFrame[2]=3;rearFrame[3]=500000;rearFrame[6]=3;
    for(unsigned t=9100;t<=24000;t+=8) v.sample(2000,t);
    assert(v.dual[2]==54000 && v.level>dim);
    rearFrame[6]=0;assert(v.controlLux()==2000);
    rearFrame[0]=0;assert(v.controlLux()==2000);
    assert(socDualLux(-1,rearFrame)==-1);
    puts("PASS cached boot, live user priority, auto resumes, rear cap and invalid rear fallback");
    reset(); ShengBacklight a; socrates_springboard_ready=0;
    a.set(2047,100); assert(soc_user_dbv==2047);
    soc_saved_dbv=564; soc_saved_off=1; a.run(600);
    assert(a.level==564 && !a.enabled && soc_user_dbv==(564|SocOff));
    socrates_springboard_ready=1; a.run(1000); runUntil(a,3000);
    a.set(750,3200); runUntil(a,3700);assert(a.level==750);
    reset(); ShengBacklight b; b.run(100); b.set(750,2100); runUntil(b,2600);
    soc_saved_dbv=2047; b.run(2700); assert(b.level==750 && soc_user_dbv==750);
    puts("PASS late UFS beats boot replay but never overrides post-start manual input");
}
int main() {bootRestore();bootAutoPreference();toggleReplay();curves();persistence();resume();coldStart();autoMode();noise();manualOnly();}

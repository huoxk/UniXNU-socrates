// SM8550 DSI0 command interface. Single writer on the backlight work loop.
// Hardware offsets, including the DSI 6G register shift.
struct M11Panel {
    bool failed = false;
    static unsigned dbv(unsigned level) {
        // Safe dim floor for M11 OLED (11-bit DBV 1..2047); 8 is comfortably dim without blanking.
        return level < 8 ? 8 : level > 2047 ? 2047 : level;
    }
    template<class IO> int send(IO &io, unsigned level) {
        if (failed) return -9;
        const unsigned v=dbv(level);
        const unsigned words[]={0xc0390003,0xff000051u | (v&0xff00) | ((v&255)<<16)};
        return batch(io,words);
    }
    template<class IO,unsigned N> static int batch(IO &io,const unsigned (&words)[N]) {
        static_assert(N && N<=16 && !(N&1),"DSI0 TPG FIFO size and pair alignment");
        if (!io.ready()) return 1;
        unsigned ctrl=io.read(4);
        if ((ctrl&0x1f7)!=0x1f5 || (io.read(0x84)&0x1000f)!=4 ||
            (io.read(0x11c)&0x3f)!=0x3f || (io.read(0x120)&0x10000)) return -2;
        // Wait up to one 120 Hz frame (~9 ms) for the DSI0 CMD-DMA / MDP_BUSY valley.
        for (int w = 0; w < 180; ++w) {
            if (!(io.read(0x3c) & 0xc0000000u) && !io.read(0x15c) && !(io.read(8) & 31)) break;
            io.delay(50);
        }
        const unsigned dma=io.read(0x3c), length=io.read(0x4c);
        if ((dma&0xc0000000u) || io.read(0x15c) || (io.read(8)&31)) return 1;
        // Clear only DMA_DONE. Preserve interrupt enables, never ack MDP frames.
        const unsigned enables=io.read(0x110)&0xaaaaaaaau;
        io.write(0x110,enables|1);
        if ((io.read(0x110)&1) || (io.read(8)&31)) return 1;
        io.write(0x15c,0x30006);
        for (unsigned word : words) io.write(0x17c,word);
        io.write(0x3c,(dma&~(1u<<26)) | (1u<<28));
        io.write(0x4c,N*4);
        bool idle=io.ready() && !(io.read(8)&31);
        bool done=false;
        if (idle) {
            io.write(0x90,1);
            for (int i=0;i<500;i++) {
                if (io.read(0x110)&1) {done=true;break;}
                io.delay(10);
            }
        }
        if (done) io.write(0x110,enables|1);
        io.write(0x15c,0);
        io.write(0x1ec,1);
        io.delay(1);
        io.write(0x1ec,0);
        io.write(0x4c,length);
        io.write(0x3c,dma);
        if (!idle) return 1;
        if (!done) return -3;
        return 0;
    }
};

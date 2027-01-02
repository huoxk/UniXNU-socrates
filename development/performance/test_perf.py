import struct, unittest
from perf_decode import decode,render
class PerfTest(unittest.TestCase):
    def test_clocks(self):
        from perf_decode import clocks,show_clocks
        b=struct.pack('<18I',1,71,*range(16))
        for raw in (b[:-1],b+b'x',None,bytes(72)):
            self.assertFalse(clocks(raw,71))
        self.assertFalse(clocks(b,70))
        d=clocks(b,71)
        self.assertEqual((d['prime_cycles_peak'],d['reserve_hits']),(10,15))
        self.assertIn('不可判定',show_clocks(dict(d,l3_candidate_khz=0)))
        self.assertEqual(show_clocks({}),'')
    def test_layout(self):
        d=decode(struct.pack('<52I',1,*range(1,52)))
        self.assertEqual(d['state_khz'],(13,14,15))
        self.assertEqual(d['turbo_samples'],(16,17,18))
        self.assertEqual(d['deadline_up'],24)
        self.assertEqual(d['failed'],30)
        self.assertEqual(d['io_proof'],33)
        self.assertEqual(d['layers'],(38,39,40,41))
        self.assertEqual(d['route'],51)
        self.assertIn('未更新',render(d,d))
    def test_wrap(self):
        a=decode(struct.pack('<I',1)+bytes(204))
        b=dict(a,seq=1,ms=1000,layers=(2,3,4,5))
        a['layers']=(0xffffffff,1,1,1)
        self.assertIn('DPU 1/2/3/4层=3/2/3/4',render(b,a))
    def test_bounds(self):
        for data in [None,bytes(204),bytes(208),bytes(212)]:
            with self.assertRaises(ValueError):decode(data)
    def test_no_activity(self):
        d=decode(struct.pack('<I',1)+bytes(204))
        self.assertIn('开关/硬件验证=0/0',render(d))
        self.assertIn('投票=0MHz',render(d))
if __name__=='__main__':unittest.main()

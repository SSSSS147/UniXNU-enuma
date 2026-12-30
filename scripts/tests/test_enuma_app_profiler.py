import sys
from pathlib import Path
import unittest

SCRIPTS = Path(__file__).resolve().parents[1]
if str(SCRIPTS) not in sys.path:
    sys.path.insert(0, str(SCRIPTS))

import enuma_app_profiler as prof


class EnumaAppProfilerTests(unittest.TestCase):
    def test_sanitize_scrubs_mac_ssid_bssid(self):
        raw = "WIFI ssid=MyHomeNet bssid=aa:bb:cc:11:22:33 peer=DE:AD:BE:EF:00:01 ok=1"
        clean = prof.sanitize_text(raw)
        self.assertNotIn("MyHomeNet", clean)
        self.assertNotIn("aa:bb:cc:11:22:33", clean)
        self.assertNotIn("DE:AD:BE:EF:00:01", clean)
        self.assertIn("ssid=<redacted>", clean)
        self.assertIn("bssid=<redacted>", clean)
        self.assertIn("<mac>", clean)

    def test_parse_status_and_deltas(self):
        s1 = prof.parse_status_line(
            "[100.0s] CPU=300/710/844 L3=300 | GPU st=10 pub=1 lvl=1 busy=0 ok=10 err=0 rc=0 | "
            "T=34/33/27 th=0 | zc=100/31 irq=1/200 bnc=1"
        )
        s2 = prof.parse_status_line(
            "[110.0s] CPU=1804/2419/3187 L3=1516 | GPU st=10 pub=1 lvl=7 busy=80 ok=50 err=0 rc=0 | "
            "T=45/40/30 th=0 | zc=350/31 irq=1/450 bnc=2"
        )
        self.assertEqual(s1["cpu_mhz"], [300, 710, 844])
        self.assertEqual(s2["temp_c"], [45, 40, 30])
        d = prof.compute_deltas(s1, s2)
        self.assertEqual(d["ok"], 40)
        self.assertEqual(d["ufs_zc_ops"], 250)
        self.assertEqual(d["ufs_irq_count"], 250)
        self.assertEqual(d["bnc"], 1)

    def test_parse_prof_and_fps(self):
        raw_prof = (
            "PROF_VENUS civac_calls=12 civac_bytes=4096 civac_us=9 vt_copies=0\r\n"
            "PROF_CS4K bytes=1048576 read_ticks=500 hash_ticks=200 cache_hits=3 cache_misses=1\r\n"
            "PROF_WIFI scan_throttled=4 scan_air=1 rx=120 tx=40\r\n"
            "PROF_DDR boost_votes=7 active=1\r\n"
            "=== END PROF ===\r\n"
        )
        parsed = prof.parse_prof_output(raw_prof)
        self.assertEqual(parsed["prof_venus"]["civac_calls"], 12)
        self.assertEqual(parsed["prof_cs4k"]["cache_hits"], 3)
        self.assertEqual(parsed["prof_wifi"]["scan_throttled"], 4)
        self.assertEqual(parsed["prof_ddr"]["boost_votes"], 7)

        raw_fps = "FRAMETIME n=120 avg_fps=112.5 avg=8.89 p50=8.33 p95=16.50 p99=24.10 >16.7=4 >33.3=1 >50=0\r\n"
        fps = prof.parse_fps_output(raw_fps)
        self.assertEqual(fps["avg_fps"], 112.5)
        self.assertEqual(fps["gt_16_7ms"], 4)
        self.assertEqual(fps["gt_33_3ms"], 1)

    def test_format_comparison_markdown(self):
        pre = {
            "last": {"fps": {"avg_fps": 60.0, "ft_p95": 25.0}, "batt": {"m_ma": -150}},
            "deltas": {"prof": {"prof_venus": {"civac_bytes": 10000000}}},
        }
        post = {
            "last": {"fps": {"avg_fps": 105.0, "ft_p95": 16.5}, "batt": {"m_ma": 20}},
            "deltas": {"prof": {"prof_venus": {"civac_bytes": 30000}}},
        }
        md = prof.format_comparison_markdown(pre, post)
        self.assertIn("`fps.avg_fps`", md)
        self.assertIn("`45.0`", md)
        self.assertIn("`batt.m_ma`", md)


if __name__ == "__main__":
    unittest.main()

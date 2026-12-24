"""Regression for mixed binary replies and text logs; never opens hardware."""
import time
import unittest
from serial_monitor import frame, frames
from overnight_soak import Soak


class RecordingTest(unittest.TestCase):
    def test_binary_payload_cannot_forge_a_reset_log(self):
        packet=frame(0x83,b"# boot reset=IWDG\r\n",seq=3)
        stream=b"#boot reset=POR\r\n"+packet+b"# host ready\r\n"
        for split in range(len(stream)+1):
            soak=Soak.__new__(Soak)
            soak.begin=time.perf_counter()-3
            soak.log_buffer={"COM13":bytearray()}
            events=[]
            soak.event=lambda kind,**kwargs:events.append((kind,kwargs))
            buffer=bytearray(); received=[]
            for chunk in (stream[:split],stream[split:]):
                buffer.extend(chunk)
                received.extend(frames(buffer,lambda data:soak.receive_log("COM13",data)))
            self.assertEqual(received,[(3,0x83,b"# boot reset=IWDG\r\n")])
            self.assertEqual([value["text"] for kind,value in events if kind=="board_log"],
                             ["#boot reset=POR","# host ready"])
            self.assertEqual(sum(kind=="new_boot_log" for kind,_ in events),1)


if __name__=="__main__":
    unittest.main()

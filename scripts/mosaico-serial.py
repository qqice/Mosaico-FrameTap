"""Bounded CDC log capture; optional explicit 1200-baud ROM-download request."""
import argparse
from datetime import datetime, timezone
from pathlib import Path
import re
import secrets
import sys
import time


LIMIT_GUIDE=[
 (0,'baseline','选择 JOYSTICK；Pocket 固定不动，保持当前朝向。点击 Center，等待。'),
 (15,'yawL1','当前朝向：Center 后等3秒，摇杆缓慢向左至自行停止，立刻松手，余下时间静置。'),
 (40,'yawR1','Center 后等3秒，摇杆缓慢向右至自行停止，立刻松手，余下时间静置。'),
 (65,'pitchU1','Center 后等3秒，摇杆缓慢向上至自行停止，立刻松手，余下时间静置。'),
 (90,'pitchD1','Center 后等3秒，摇杆缓慢向下至自行停止，立刻松手，余下时间静置。'),
 (115,'flip','点击 Center，等3秒，再点击180 deg；等待转完，勿移动 Pocket 机身。'),
 (135,'yawL2','另一朝向：Center 后等3秒，摇杆缓慢向左至自行停止，立刻松手，余下时间静置。'),
 (160,'yawR2','Center 后等3秒，摇杆缓慢向右至自行停止，立刻松手，余下时间静置。'),
 (185,'pitchU2','Center 后等3秒，摇杆缓慢向上至自行停止，立刻松手，余下时间静置。'),
 (210,'pitchD2','Center 后等3秒，摇杆缓慢向下至自行停止，立刻松手，余下时间静置。'),
 (235,'restore','点击 Center，等3秒，再点击180 deg返回原朝向；松开所有控件。'),
 (250,'magnetic','只转 Mosaico，不碰屏幕：依次让屏幕朝上/朝下/上边朝上/下边朝上/左边朝上/右边朝上，各停3秒；勿拉扯USB线。'),
 (290,'finish','将 Mosaico 放平，不操作；等待采集结束。'),
]
SELFIE_GUIDE=[
    (0,'selfiePrep','选择 JOYSTICK。Center后看终端朝向提示：若未就绪，点180 deg使yaw接近正负180度。就绪后不要再点Center。'),
    (15,'selfieU','目标朝向已核对：摇杆缓慢向上至自行停止，立刻松手，保持。不要用手掰镜头。'),
    (40,'selfieSet','点击Center后重新看终端朝向提示；若未就绪，点180 deg。必须恢复yaw接近正负180度，再保持不动。'),
    (55,'selfieD','目标朝向已核对：摇杆缓慢向下至自行停止，立刻松手，保持。'),
    (80,'selfieDone','松开所有控件；可按Center恢复。等待结束，并报告两段开始时实际镜头朝向。'),
]

FIXED_ACTIONS={
    "ble-scan": "Restart local BLE discovery; no raw camera command",
    "ui-hold-test": "Shadow GUI long press with camera writes isolated",
    "ui-menu-test": "Local radial overlay geometry only; no camera action",
    "haptic-test": "One 50ms motor pulse in JOYSTICK mode; no camera command",
    "haptic-double-test": "Two 50ms acknowledgement pulses; no camera input",
}
ACTION_CHOICES={
    "gauge": (("audit","apply","restore","access","history","model"),
              "Typed local BQ27220 RAM diagnostic/configuration; no camera writes"),
    "settings": (("refresh","video-test","zoom-test","photo-test","photo-file-test","photo-size-test",
                  "hd-test","27k-test","mode-photo","mode-video"),
                 "Typed camera refresh or one setting change/readback/restore; never shoots"),
    "video": (("keyframe","live","fast","quick","1500","1200","1000","off","show","hide","fresh",
               "balance","trace-on","trace","bench","loss-test","burst","burst6","idr"),
              "Bounded video or page diagnostics; never presses Hold or sends nonzero motion"),
    "probe": (("yaw+","yaw-","pitch+","pitch-"),
              "One low-offset 200ms motion probe; prepare a clear space around the gimbal first"),
}


def parse_args(argv=None):
    p=argparse.ArgumentParser(allow_abbrev=False)
    p.add_argument('--port')
    p.add_argument('--seconds',type=int,default=15)
    actions=p.add_mutually_exclusive_group()
    actions.add_argument('--enter-download',action='store_true',help='Request 1200-baud recovery; verify ROM and chip separately')
    actions.add_argument('--selftest',action='store_true',help='Require a passing MCU result for this request; disconnect the camera first')
    for flag,help_text in FIXED_ACTIONS.items():
        actions.add_argument('--'+flag,action='store_const',dest='command',const=flag,help=help_text)
    for flag,(choices,help_text) in ACTION_CHOICES.items():
        actions.add_argument('--'+flag,choices=choices,help=help_text)
    actions.add_argument('--guided-limits',action='store_true',help='300s manual pose/limit guide; serial writes are timestamp markers only')
    actions.add_argument('--guided-opposite-pitch','--guided-selfie-pitch',dest='guided_selfie_pitch',action='store_true',help='90s missing opposite-pole pitch endpoints; verify actual yaw after Center')
    args=p.parse_args(argv)
    if not 1<=args.seconds<=900:p.error("seconds must be 1..900 (bounded capture)")
    if args.guided_limits:args.seconds=300
    if args.guided_selfie_pitch:args.seconds=90
    return args


def action_command(args):
    if args.command:return args.command
    for family in ACTION_CHOICES:
        choice=getattr(args,family)
        if choice:return f"{family}-{choice}"
    return None


def guided_fault(line):
    return line=="OFT_UDP_STATUS state=fault" or any(s in line for s in (
        "Guru Meditation","assert failed","Brownout detector","panic_abort"))


def download_unverified(reason):
    print(f"ROM download mode not verified: {reason}",file=sys.stderr,flush=True)
    return 1


def capture(args, uart, path, request=None):
    guided=args.guided_limits or args.guided_selfie_pitch
    guide=SELFIE_GUIDE if args.guided_selfie_pitch else LIMIT_GUIDE
    command=f"selftest {request}" if args.selftest else action_command(args)
    probe_accepted=False;probe_complete=False;probe_receipt=False
    probe_nonzero=0;probe_zero=0;pending=b"";drop_partial=False
    # pyserial write() has a deadline; flush()/tcdrain() does not.
    if command:
        uart.write((command+"\n").encode("ascii"))
    start=time.monotonic();end=start+args.seconds;phase=0;marker_ack=False
    guide_yaw=None;guide_yaw_at=0;pose_ready_previous=None;guide_clock_us=0;guide_sample_us=0
    if guided:
        print(f"手动采集{args.seconds}秒：软件不自动移动相机；到端点立刻松手，不用手掰镜头。\n任何异常先松开摇杆。Ctrl+C只结束采集，不替你松开摇杆。",flush=True)
        if args.guided_limits:print("注意：Center可能改变前后朝向，阶段编号不能证明是不同朝向。需补自拍pitch时请使用 --guided-selfie-pitch。",flush=True)
    with path.open("wb") as log:
        while time.monotonic()<end:
            if guided and time.monotonic()-start>10 and not marker_ack:
                raise SystemExit("未收到开发板时间标记确认，停止指导。请松开摇杆，保留日志。")
            if guided and phase<len(guide) and time.monotonic()-start>=guide[phase][0]:
                at,name,instruction=guide[phase]
                if args.guided_selfie_pitch and name in ("selfieU","selfieD"):
                    if guide_yaw is None or abs(guide_yaw)<150 or time.monotonic()-guide_yaw_at>2 or not guide_clock_us or abs(guide_clock_us-guide_sample_us)>2000000:
                        raise SystemExit(f"目标朝向未就绪或反馈过期（yaw={guide_yaw}），停止指导。请勿开始动作；不按按钮次数推断朝向。")
                uart.write(("mark-"+name+"\n").encode("ascii"))
                print(f"\n[{at:03d}/{args.seconds}s] {instruction}",flush=True);phase+=1
            try:
                data=uart.read(4096)
            except OSError as exc:  # pyserial SerialException is an OSError
                if args.enter_download:
                    return download_unverified(f"1200-baud request sent; serial read failed ({exc}). Re-enumerate and verify the chip/port before flashing.")
                raise
            if not data:continue
            log.write(data);log.flush()
            if not guided:print(data.decode("utf-8",errors="replace"),end="",flush=True)
            if not (args.selftest or args.enter_download or guided or args.probe):continue
            rows=(pending+data).split(b"\n");pending=rows.pop()
            for row in rows:
                if drop_partial:
                    drop_partial=False
                    continue
                line=row.removesuffix(b"\r").decode("utf-8",errors="replace")
                if args.selftest:
                    match=re.fullmatch(r"OFT_SELFTEST request=([0-9a-f]{16}) result=(pass|fail|refused)",line)
                    if match and match[1]==request:
                        return 0 if match[2]=="pass" else 1
                elif args.enter_download and line.startswith("OFT_DOWNLOAD cancelled:"):
                    return download_unverified(line)
                elif guided:
                    if 'OFT_MARK ' in line:marker_ack=True
                    clock_match=re.search(r'OFT_BOOT .*uptime_ms=(\d+)',line)
                    if clock_match:guide_clock_us=int(clock_match[1])*1000
                    m=re.search(r'OFT_GIMBAL_SNAPSHOT us=(\d+) duml=([0-9a-f]{124})',line)
                    if args.guided_selfie_pitch and m:
                        raw=bytes.fromhex(m[2]);guide_sample_us=int(m[1]);guide_yaw=int.from_bytes(raw[27:29],'little',signed=True)/100;guide_yaw_at=time.monotonic()
                        ready=abs(guide_yaw)>=150
                        if phase in (1,3) and ready!=pose_ready_previous:
                            print(f'朝向: yaw={guide_yaw:.2f} -> '+('目标朝向已就绪，请保持' if ready else '目标朝向未就绪，请按180 deg后再看提示'),flush=True)
                        pose_ready_previous=ready if phase in (1,3) else None
                    if guided_fault(line):
                        print(line,flush=True)
                        raise SystemExit('检测到开发板异常，停止指导。请立即松开摇杆；不自动重试。')
                elif args.probe:
                    if 'OFT_PROBE request=' in line and 'accepted=1' in line:probe_accepted=True
                    if probe_accepted:
                        match=re.search(r'oft_udp: stick .*yaw_offset=(-?\d+) pitch_offset=(-?\d+)',line)
                        if match:
                            probe_receipt=False # require a receipt after the latest stop, not a priming zero
                            if int(match[1]) or int(match[2]):probe_nonzero+=1
                            else:probe_zero+=1
                        if 'probe complete; three priming zeros, one nonzero, two stop zeros' in line:probe_complete=True
                        if 'OFT_UDP_STOP receipt=1' in line:probe_receipt=True
            if len(pending)>4096:
                pending=b"";drop_partial=True
    if args.selftest:
        print(f"No result for selftest request {request}; see {path}.",file=sys.stderr)
        return 1
    if args.enter_download:
        return download_unverified("1200-baud request sent; re-enumerate and verify the chip/port before flashing.")
    if guided:print(f"采集结束，原始数据：{path}。请说明是否完成全部端点、是否有异常。",flush=True)
    if args.probe:
        passed=probe_accepted and probe_complete and probe_nonzero==1 and probe_zero==5 and probe_receipt
        print(f"Probe transport check: accepted={probe_accepted} nonzero={probe_nonzero} zeros={probe_zero} (3 priming + 2 stop) receipt={probe_receipt}; physical direction/stop still require observation.")
        if not passed:raise SystemExit("Probe acceptance incomplete: inspect the archived log; do not increase output or repeat blindly.")
    return 0


def main(argv=None):
    args=parse_args(argv)
    import serial
    from serial.tools import list_ports

    ports=[s for s in list_ports.comports() if s.vid==0x303A
           and (not args.enter_download or s.pid==0x4001)
           and (not args.port or s.device==args.port)]
    if len(ports)!=1:raise SystemExit("Expected one identified Espressif USB port; re-enumerate or specify --port")
    port=ports[0].device
    root=Path(__file__).resolve().parent.parent/"artifacts/mosaico/logs"
    root.mkdir(parents=True,exist_ok=True)
    path=root/(datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")+"-cdc.txt")
    uart=serial.Serial(port=None,baudrate=1200 if args.enter_download else 115200,timeout=.2,write_timeout=2.0)
    uart.port=port;uart.dtr=True;uart.rts=False
    print(f"CDC port={port} log={path} download_request={args.enter_download}",flush=True)
    try:
        try:
            uart.open()
        except serial.SerialException as exc:
            if args.enter_download:
                return download_unverified(f"could not complete opening the selected port at 1200 baud ({exc}); request delivery unknown.")
            raise
        return capture(args,uart,path,secrets.token_hex(8) if args.selftest else None)
    finally:
        uart.close()


if __name__=="__main__":
    sys.exit(main())

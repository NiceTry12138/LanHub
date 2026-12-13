import lanhub from 'liblanhub_napi.so';
import { batteryInfo, deviceInfo, pasteboard } from '@kit.BasicServicesKit';
import { photoAccessHelper } from '@kit.MediaLibraryKit';
import { fileIo } from '@kit.CoreFileKit';
import { common } from '@kit.AbilityKit';

interface PeerItem {
  device_id: string;
  device_name: string;
  os: string;
  ip: string;
  port: number;
  fp_short: string;
  paired: boolean;
  connected: boolean;
  battery_pct: number;
  is_charging: boolean;
  net_rx_bps: number;
  net_tx_bps: number;
  unread_notifications: number;
}

interface PeersEnvelope {
  peers?: PeerItem[];
}

interface LogPayload {
  level?: string;
  message?: string;
}

interface PairPinPayload {
  peer_name?: string;
  session_id?: string;
  pin?: string;
}

interface PairResultPayload {
  success?: boolean;
  fatal?: boolean;
  error?: string;
}

interface ClipPayload {
  clip_id?: string;
  kind?: string;
  source_device_name?: string;
  text?: string;
  file_path?: string;
}

interface TransferPayload {
  transfer_id?: string;
  direction?: string;
  peer_name?: string;
  file_name?: string;
  progress?: number;
  done?: boolean;
  ok?: boolean;
  saved_path?: string;
}

interface ClipRecord {
  id: string;
  kind: string;
  source: string;
  text: string;
  filePath: string;
}

interface TransferRecord {
  id: string;
  direction: string;
  peerName: string;
  fileName: string;
  progress: number;
  done: boolean;
  ok: boolean;
  savedPath: string;
}

@Entry
@Component
struct Index {
  @State fpShort: string = '';
  @State batteryPct: number = -1;
  @State isCharging: boolean = false;
  @State peers: PeerItem[] = [];
  @State clips: ClipRecord[] = [];
  @State transfers: TransferRecord[] = [];
  @State logs: string[] = [];

  @State pinDisplayText: string = '';
  @State pinDisplayPeer: string = '';
  @State pinDisplaySid: string = '';

  @State pinInputPeer: string = '';
  @State pinInputSid: string = '';
  @State pinInputValue: string = '';
  @State pinError: string = '';

  private timerId: number = -1;

  aboutToAppear(): void {
    const ctx = getContext(this) as common.UIAbilityContext;
    const dataDir: string = ctx.filesDir;
    const devName: string = deviceInfo.marketName || deviceInfo.productModel || 'HarmonyOS';

    lanhub.init(devName, dataDir, (eventType: number, json: string) => {
      this.handleCoreEvent(eventType, json);
    });
    this.fpShort = lanhub.getFingerprintShort();
    lanhub.start();
    this.refreshMetrics();
    this.timerId = setInterval(() => {
      this.refreshMetrics();
    }, 2000);
  }

  aboutToDisappear(): void {
    if (this.timerId >= 0) {
      clearInterval(this.timerId);
      this.timerId = -1;
    }
    lanhub.stop();
  }

  private refreshMetrics(): void {
    try {
      this.batteryPct = batteryInfo.batterySOC;
      this.isCharging = batteryInfo.chargingStatus === batteryInfo.BatteryChargeState.ENABLE ||
        batteryInfo.chargingStatus === batteryInfo.BatteryChargeState.FULL;
      lanhub.updateStatus(this.batteryPct, this.isCharging, 0, 0);
    } catch {
      // ignore when battery API unavailable
    }
  }

  private handleCoreEvent(eventType: number, json: string): void {
    try {
      if (eventType === 1) {
        const env = JSON.parse(json) as PeersEnvelope;
        this.peers = env.peers ?? [];
      } else if (eventType === 2) {
        const lp = JSON.parse(json) as LogPayload;
        const msg: string = `[${lp.level ?? 'INFO'}] ${lp.message ?? ''}`;
        const nextLogs: string[] = [msg].concat(this.logs.slice(0, 199));
        this.logs = nextLogs;
      } else if (eventType === 3) {
        const pp = JSON.parse(json) as PairPinPayload;
        this.pinDisplayPeer = pp.peer_name ?? '设备';
        this.pinDisplaySid = pp.session_id ?? '';
        this.pinDisplayText = pp.pin ?? '';
      } else if (eventType === 7) {
        const pi = JSON.parse(json) as PairPinPayload;
        this.pinInputPeer = pi.peer_name ?? '设备';
        this.pinInputSid = pi.session_id ?? '';
        this.pinInputValue = '';
        this.pinError = '';
      } else if (eventType === 4) {
        const pr = JSON.parse(json) as PairResultPayload;
        const ok: boolean = pr.success === true;
        const fatal: boolean = pr.fatal !== false;
        if (ok || fatal) {
          this.pinDisplaySid = '';
          this.pinInputSid = '';
          this.pinError = '';
        } else {
          this.pinError = pr.error ?? '配对码错误';
        }
      } else if (eventType === 5) {
        const cp = JSON.parse(json) as ClipPayload;
        const rec: ClipRecord = {
          id: cp.clip_id ?? String(Date.now()),
          kind: cp.kind ?? 'text',
          source: cp.source_device_name ?? '对端',
          text: cp.text ?? '',
          filePath: cp.file_path ?? ''
        };
        this.clips = [rec].concat(this.clips.slice(0, 29));
        if (rec.kind === 'text' && rec.text.length > 0) {
          this.writePasteboardText(rec.text);
        }
      } else if (eventType === 6) {
        const tp = JSON.parse(json) as TransferPayload;
        const rec: TransferRecord = {
          id: tp.transfer_id ?? '',
          direction: tp.direction ?? 'recv',
          peerName: tp.peer_name ?? '对端',
          fileName: tp.file_name ?? '',
          progress: tp.progress ?? 0,
          done: tp.done === true,
          ok: tp.ok === true,
          savedPath: tp.saved_path ?? ''
        };
        const idx: number = this.transfers.findIndex((t: TransferRecord) => t.id === rec.id);
        if (idx >= 0) {
          const next: TransferRecord[] = this.transfers.slice();
          next[idx] = rec;
          this.transfers = next;
        } else {
          this.transfers = [rec].concat(this.transfers);
        }
      }
    } catch {
      // ignore malformed JSON
    }
  }

  private writePasteboardText(text: string): void {
    try {
      const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, text);
      pasteboard.getSystemPasteboard().setData(data);
    } catch {
      // ignore
    }
  }

  private pushClipboardNow(): void {
    try {
      pasteboard.getSystemPasteboard().getData().then((data: pasteboard.PasteData) => {
        const text: string = data.getPrimaryText();
        if (text && text.length > 0) {
          lanhub.sendClipboardText(text);
          const rec: ClipRecord = {
            id: String(Date.now()),
            kind: 'text',
            source: '本机',
            text: text,
            filePath: ''
          };
          this.clips = [rec].concat(this.clips);
        }
      });
    } catch {
      // ignore
    }
  }

  private pickAndSendImages(peerId: string): void {
    const picker = new photoAccessHelper.PhotoViewPicker();
    const opts = new photoAccessHelper.PhotoSelectOptions();
    opts.MIMEType = photoAccessHelper.PhotoViewMIMETypes.IMAGE_TYPE;
    opts.maxSelectNumber = 9;
    const ctx = getContext(this) as common.UIAbilityContext;
    picker.select(opts).then((res: photoAccessHelper.PhotoSelectResult) => {
      for (const uri of res.photoUris) {
        try {
          const src = fileIo.openSync(uri, fileIo.OpenMode.READ_ONLY);
          const name: string = `hm_${Date.now()}.jpg`;
          const dstPath: string = `${ctx.cacheDir}/${name}`;
          fileIo.copyFileSync(src.fd, dstPath);
          fileIo.closeSync(src);
          lanhub.sendImageFile(peerId, dstPath, name);
        } catch {
          // skip unreadable uri
        }
      }
    });
  }

  build() {
    Column() {
      Row() {
        Column() {
          Text('LanHub HarmonyOS').fontSize(18).fontWeight(FontWeight.Bold)
          Text(`FP: ${this.fpShort} · 电量: ${this.batteryPct >= 0 ? this.batteryPct + '%' : '--'}`)
            .fontSize(12).fontColor('#666666')
        }.alignItems(HorizontalAlign.Start)
        Blank()
        Button('扫描').height(32).onClick(() => {
          lanhub.triggerScan();
        })
      }.width('100%').padding(12)

      if (this.pinDisplaySid.length > 0) {
        Column({ space: 8 }) {
          Text(`「${this.pinDisplayPeer}」请求配对，6 位配对码：`).fontSize(14)
          Text(this.pinDisplayText).fontSize(32).fontWeight(FontWeight.Bold).fontColor('#2563EB')
          Button('取消').onClick(() => {
            lanhub.cancelPair(this.pinDisplaySid);
            this.pinDisplaySid = '';
          })
        }.width('92%').padding(14).backgroundColor('#EFF6FF').borderRadius(12).margin({ bottom: 8 })
      }

      if (this.pinInputSid.length > 0) {
        Column({ space: 8 }) {
          Text(`请输入「${this.pinInputPeer}」屏幕上的 6 位配对码：`).fontSize(14)
          TextInput({ placeholder: '6 位数字', text: this.pinInputValue })
            .type(InputType.Number)
            .maxLength(6)
            .onChange((v: string) => { this.pinInputValue = v; })
          if (this.pinError.length > 0) {
            Text(this.pinError).fontSize(12).fontColor('#DC2626')
          }
          Row({ space: 10 }) {
            Button('取消').onClick(() => {
              lanhub.cancelPair(this.pinInputSid);
              this.pinInputSid = '';
            })
            Button('确认配对').onClick(() => {
              if (this.pinInputValue.length === 6) {
                lanhub.submitPin(this.pinInputSid, this.pinInputValue);
              }
            })
          }
        }.width('92%').padding(14).backgroundColor('#EFF6FF').borderRadius(12).margin({ bottom: 8 })
      }

      Tabs({ barPosition: BarPosition.End }) {
        TabContent() {
          List({ space: 10 }) {
            ForEach(this.peers, (p: PeerItem) => {
              ListItem() {
                Column({ space: 6 }) {
                  Row() {
                    Text(p.device_name).fontSize(16).fontWeight(FontWeight.Medium)
                    Blank()
                    Text(p.paired && p.connected ? '已加密连接' : (p.paired ? '重连中' : '未配对'))
                      .fontSize(12).fontColor(p.paired && p.connected ? '#16A34A' : '#EA580C')
                  }.width('100%')
                  Text(`${p.os.toUpperCase()} · ${p.ip}:${p.port} · FP ${p.fp_short}`).fontSize(12).fontColor('#666666')
                  Text(`电量: ${p.battery_pct >= 0 ? p.battery_pct + '%' : '--'} | 消息: ${p.unread_notifications >= 0 ? p.unread_notifications : '--'}`).fontSize(12)
                  Row({ space: 8 }) {
                    Blank()
                    if (p.paired) {
                      Button('发图').height(30).onClick(() => {
                        this.pickAndSendImages(p.device_id);
                      })
                      Button('取消配对').height(30).onClick(() => {
                        lanhub.unpair(p.device_id);
                      })
                    } else {
                      Button('6位PIN配对').height(30).onClick(() => {
                        lanhub.startPair(p.device_id);
                      })
                    }
                  }.width('100%')
                }.width('100%').padding(12).backgroundColor('#F3F4F6').borderRadius(10)
              }
            })
          }.padding(12).width('100%').height('100%')
        }.tabBar('设备')

        TabContent() {
          Column({ space: 8 }) {
            Button('推送本机剪贴板').onClick(() => {
              this.pushClipboardNow();
            })
            List({ space: 8 }) {
              ForEach(this.clips, (c: ClipRecord) => {
                ListItem() {
                  Column({ space: 4 }) {
                    Text(`${c.source} · ${c.kind}`).fontSize(12).fontColor('#666666')
                    Text(c.kind === 'text' ? c.text : c.filePath).fontSize(14)
                  }.width('100%').padding(10).backgroundColor('#F3F4F6').borderRadius(8)
                }
              })
            }.layoutWeight(1).width('100%')
          }.padding(12).width('100%').height('100%')
        }.tabBar('剪贴板')

        TabContent() {
          Column({ space: 8 }) {
            Button('选择原图发送').onClick(() => {
              this.pickAndSendImages('');
            })
            List({ space: 8 }) {
              ForEach(this.transfers, (t: TransferRecord) => {
                ListItem() {
                  Column({ space: 4 }) {
                    Text(`${t.fileName} (${t.direction === 'send' ? '→' : '←'} ${t.peerName})`).fontSize(14)
                    Text(t.done ? (t.ok ? `完成: ${t.savedPath}` : '失败') : `${t.progress}%`).fontSize(12).fontColor('#666666')
                  }.width('100%').padding(10).backgroundColor('#F3F4F6').borderRadius(8)
                }
              })
            }.layoutWeight(1).width('100%')
          }.padding(12).width('100%').height('100%')
        }.tabBar('传图')

        TabContent() {
          List({ space: 4 }) {
            ForEach(this.logs, (line: string) => {
              ListItem() {
                Text(line).fontSize(11).fontColor('#374151')
              }
            })
          }.padding(12).width('100%').height('100%')
        }.tabBar('日志')
      }.layoutWeight(1)
    }.width('100%').height('100%')
  }
}

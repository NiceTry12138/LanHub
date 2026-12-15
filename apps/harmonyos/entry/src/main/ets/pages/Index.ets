import lanhub from 'liblanhub_napi.so';
import { batteryInfo, deviceInfo, pasteboard } from '@kit.BasicServicesKit';
import { photoAccessHelper } from '@kit.MediaLibraryKit';
import { fileIo } from '@kit.CoreFileKit';
import { common } from '@kit.AbilityKit';
import { image } from '@kit.ImageKit';

interface PeerItem {
  device_id: string;
  device_name: string;
  os: string;
  ip: string;
  port: number;
  fp_short: string;
  paired: boolean;
  connected: boolean;
  via_relay?: boolean;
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

interface RemoteSessionPayload {
  action?: string;
  peer_id?: string;
}

interface PointerInputMsg {
  kind: string;
  action: string;
  nx: number;
  ny: number;
  dx: number;
  dy: number;
}

interface KeyInputMsg {
  kind: string;
  action: string;
  key: string;
}

interface TextInputMsg {
  kind: string;
  action: string;
  text: string;
}

interface SystemInputMsg {
  kind: string;
  action: string;
}

interface RelayConfigPayload {
  enabled?: boolean;
  connected?: boolean;
  host?: string;
  port?: number;
  token?: string;
  status?: string;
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

  @State remotePeerId: string = '';
  @State remotePeerName: string = '';
  @State remotePeerOs: string = '';
  @State remotePixelMap: image.PixelMap | null = null;
  @State remoteRightClick: boolean = false;
  @State remoteShowKb: boolean = false;
  @State remoteTextInput: string = '';

  @State showRelayPanel: boolean = false;
  @State relayEnabled: boolean = false;
  @State relayConnected: boolean = false;
  @State relayHost: string = '';
  @State relayPortStr: string = '53320';
  @State relayToken: string = '';
  @State relayStatus: string = '未配置（仅局域网）';

  private canvasW: number = 1;
  private canvasH: number = 1;
  private frameW: number = 0;
  private frameH: number = 0;
  private decodingFrame: boolean = false;
  private timerId: number = -1;

  aboutToAppear(): void {
    const ctx = getContext(this) as common.UIAbilityContext;
    const dataDir: string = ctx.filesDir;
    const devName: string = deviceInfo.marketName || deviceInfo.productModel || 'HarmonyOS';

    lanhub.init(devName, dataDir, (eventType: number, json: string) => {
      this.handleCoreEvent(eventType, json);
    });
    lanhub.setVideoCallback((peerId: string, width: number, height: number, codec: number, data: ArrayBuffer) => {
      this.handleVideoFrame(peerId, width, height, codec, data);
    });
    this.fpShort = lanhub.getFingerprintShort();
    this.applyRelayConfigJson(lanhub.getRelayConfigJson());
    lanhub.start();
    this.refreshMetrics();
    this.timerId = setInterval(() => {
      this.refreshMetrics();
    }, 2000);
  }

  aboutToDisappear(): void {
    this.stopRemoteControl();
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
      } else if (eventType === 9) {
        const rs = JSON.parse(json) as RemoteSessionPayload;
        if (rs.action === 'stop' && rs.peer_id === this.remotePeerId) {
          this.stopRemoteControl();
        }
      } else if (eventType === 11) {
        this.applyRelayConfigJson(json);
      }
    } catch {
      // ignore malformed JSON
    }
  }

  private applyRelayConfigJson(json: string): void {
    try {
      const cfg = JSON.parse(json) as RelayConfigPayload;
      this.relayEnabled = cfg.enabled === true;
      this.relayConnected = cfg.connected === true;
      this.relayHost = cfg.host ?? '';
      const p: number = cfg.port ?? 53320;
      this.relayPortStr = p > 0 ? String(p) : '53320';
      this.relayToken = cfg.token ?? '';
      this.relayStatus = cfg.status ?? '未配置（仅局域网）';
    } catch {
      // ignore
    }
  }

  private startRemoteControl(p: PeerItem): void {
    this.remotePeerId = p.device_id;
    this.remotePeerName = p.device_name;
    this.remotePeerOs = p.os;
    this.remoteRightClick = false;
    this.remoteShowKb = false;
    this.remoteTextInput = '';
    this.frameW = 0;
    this.frameH = 0;
    if (this.remotePixelMap !== null) {
      this.remotePixelMap.release();
      this.remotePixelMap = null;
    }
    lanhub.remoteStart(p.device_id, 15, 960, 2);
  }

  private stopRemoteControl(): void {
    if (this.remotePeerId.length > 0) {
      lanhub.remoteStop(this.remotePeerId);
    }
    this.remotePeerId = '';
    this.remotePeerName = '';
    this.remotePeerOs = '';
    if (this.remotePixelMap !== null) {
      this.remotePixelMap.release();
      this.remotePixelMap = null;
    }
  }

  private handleVideoFrame(peerId: string, width: number, height: number, codec: number, data: ArrayBuffer): void {
    if (peerId !== this.remotePeerId || codec !== 2 || this.decodingFrame) {
      return;
    }
    this.frameW = width;
    this.frameH = height;
    this.decodingFrame = true;
    try {
      const src: image.ImageSource = image.createImageSource(data);
      src.createPixelMap().then((pm: image.PixelMap) => {
        const prev: image.PixelMap | null = this.remotePixelMap;
        this.remotePixelMap = pm;
        if (prev !== null) {
          prev.release();
        }
        src.release();
        this.decodingFrame = false;
      }).catch(() => {
        src.release();
        this.decodingFrame = false;
      });
    } catch {
      this.decodingFrame = false;
    }
  }

  private sendRemotePointer(action: string, nx: number, ny: number, dx: number, dy: number): void {
    if (this.remotePeerId.length === 0) return;
    const msg: PointerInputMsg = {
      kind: 'pointer',
      action: action,
      nx: nx,
      ny: ny,
      dx: dx,
      dy: dy
    };
    lanhub.remoteSendInput(this.remotePeerId, JSON.stringify(msg));
  }

  private sendRemoteKey(key: string): void {
    if (this.remotePeerId.length === 0) return;
    const msg: KeyInputMsg = { kind: 'key', action: 'press', key: key };
    lanhub.remoteSendInput(this.remotePeerId, JSON.stringify(msg));
  }

  private sendRemoteText(text: string): void {
    if (this.remotePeerId.length === 0 || text.length === 0) return;
    const msg: TextInputMsg = { kind: 'key', action: 'text', text: text };
    lanhub.remoteSendInput(this.remotePeerId, JSON.stringify(msg));
  }

  private sendRemoteSystem(action: string): void {
    if (this.remotePeerId.length === 0) return;
    const msg: SystemInputMsg = { kind: 'system', action: action };
    lanhub.remoteSendInput(this.remotePeerId, JSON.stringify(msg));
  }

  private handleCanvasTouch(ev: TouchEvent): void {
    if (ev.touches.length === 0 || this.canvasW <= 1 || this.canvasH <= 1) return;
    const tx: number = ev.touches[0].x;
    const ty: number = ev.touches[0].y;
    let drawX: number = 0;
    let drawY: number = 0;
    let drawW: number = this.canvasW;
    let drawH: number = this.canvasH;
    if (this.frameW > 0 && this.frameH > 0) {
      const scale: number = Math.min(this.canvasW / this.frameW, this.canvasH / this.frameH);
      drawW = this.frameW * scale;
      drawH = this.frameH * scale;
      drawX = (this.canvasW - drawW) / 2;
      drawY = (this.canvasH - drawH) / 2;
    }
    const nx: number = Math.max(0, Math.min(1, (tx - drawX) / Math.max(1, drawW)));
    const ny: number = Math.max(0, Math.min(1, (ty - drawY) / Math.max(1, drawH)));
    if (ev.type === TouchType.Down) {
      if (this.remoteRightClick) {
        this.sendRemotePointer('right_click', nx, ny, 0, 0);
      } else {
        this.sendRemotePointer('down', nx, ny, 0, 0);
      }
    } else if (ev.type === TouchType.Move) {
      if (!this.remoteRightClick) {
        this.sendRemotePointer('move', nx, ny, 0, 0);
      }
    } else if (ev.type === TouchType.Up || ev.type === TouchType.Cancel) {
      if (!this.remoteRightClick) {
        this.sendRemotePointer('up', nx, ny, 0, 0);
      }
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
      if (this.remotePeerId.length > 0) {
        Column() {
        Row({ space: 6 }) {
          Text(`远控: ${this.remotePeerName}`).fontSize(14).fontColor('#FFFFFF').fontWeight(FontWeight.Medium)
          Blank()
          Button(this.remoteRightClick ? '右键:开' : '左键').height(28).fontSize(12).onClick(() => {
            this.remoteRightClick = !this.remoteRightClick;
          })
          Button('键盘').height(28).fontSize(12).onClick(() => {
            this.remoteShowKb = !this.remoteShowKb;
          })
          Button('断开').height(28).fontSize(12).backgroundColor('#DC2626').onClick(() => {
            this.stopRemoteControl();
          })
        }.width('100%').padding({ left: 10, right: 10, top: 6, bottom: 6 }).backgroundColor('#111827')

        Stack() {
          if (this.remotePixelMap !== null) {
            Image(this.remotePixelMap)
              .width('100%')
              .height('100%')
              .objectFit(ImageFit.Contain)
          } else {
            Text(`正在等待 ${this.remotePeerName} 推送画面...`).fontSize(14).fontColor('#D1D5DB')
          }
        }
        .layoutWeight(1)
        .width('100%')
        .backgroundColor('#000000')
        .onAreaChange((_: Area, newValue: Area) => {
          this.canvasW = Number(newValue.width);
          this.canvasH = Number(newValue.height);
        })
        .onTouch((ev: TouchEvent) => {
          this.handleCanvasTouch(ev);
        })

        if (this.remoteShowKb) {
          Column({ space: 8 }) {
            Row({ space: 6 }) {
              TextInput({ placeholder: '输入中文或英文发送...', text: this.remoteTextInput })
                .layoutWeight(1)
                .backgroundColor('#FFFFFF')
                .onChange((v: string) => { this.remoteTextInput = v; })
              Button('发送').height(34).onClick(() => {
                if (this.remoteTextInput.length > 0) {
                  this.sendRemoteText(this.remoteTextInput);
                  this.remoteTextInput = '';
                }
              })
            }.width('100%')

            Row({ space: 6 }) {
              Button('回车').height(30).fontSize(12).onClick(() => { this.sendRemoteKey('enter'); })
              Button('退格').height(30).fontSize(12).onClick(() => { this.sendRemoteKey('backspace'); })
              Button('Esc').height(30).fontSize(12).onClick(() => { this.sendRemoteKey('escape'); })
              Button('上滚').height(30).fontSize(12).onClick(() => { this.sendRemotePointer('scroll', 0.5, 0.5, 0, 120); })
              Button('下滚').height(30).fontSize(12).onClick(() => { this.sendRemotePointer('scroll', 0.5, 0.5, 0, -120); })
            }.width('100%').justifyContent(FlexAlign.SpaceEvenly)

            if (this.remotePeerOs.toLowerCase() === 'android') {
              Row({ space: 8 }) {
                Button('返回').height(30).fontSize(12).onClick(() => { this.sendRemoteSystem('back'); })
                Button('Home').height(30).fontSize(12).onClick(() => { this.sendRemoteSystem('home'); })
                Button('多任务').height(30).fontSize(12).onClick(() => { this.sendRemoteSystem('recents'); })
              }.width('100%').justifyContent(FlexAlign.SpaceEvenly)
            }
          }.width('100%').padding(10).backgroundColor('#1F2937')
        }
      }.width('100%').height('100%').backgroundColor('#000000')
    } else {
      Column() {
      Row() {
        Column() {
          Text('LanHub HarmonyOS').fontSize(18).fontWeight(FontWeight.Bold)
          Text(`FP: ${this.fpShort} · 电量: ${this.batteryPct >= 0 ? this.batteryPct + '%' : '--'}`)
            .fontSize(12).fontColor('#666666')
        }.alignItems(HorizontalAlign.Start)
        Blank()
        Button(this.relayConnected ? '中继已连' : (this.relayEnabled ? '中继中' : '中继服务器'))
          .height(32)
          .margin({ right: 6 })
          .onClick(() => {
            this.showRelayPanel = !this.showRelayPanel;
          })
        Button('扫描').height(32).onClick(() => {
          lanhub.triggerScan();
        })
      }.width('100%').padding(12)

      if (this.showRelayPanel) {
        Column({ space: 8 }) {
          Text('远程中继服务器（额外接入，局域网仍优先直连）').fontSize(13).fontWeight(FontWeight.Medium)
          Text(`状态：${this.relayStatus}`).fontSize(12).fontColor(this.relayConnected ? '#16A34A' : '#EA580C')
          TextInput({ placeholder: '服务器 IP 或域名（如 1.2.3.4）', text: this.relayHost })
            .onChange((v: string) => { this.relayHost = v; })
          TextInput({ placeholder: '端口（默认 53320）', text: this.relayPortStr })
            .type(InputType.Number)
            .onChange((v: string) => { this.relayPortStr = v; })
          TextInput({ placeholder: '接入密钥 Token（可选）', text: this.relayToken })
            .onChange((v: string) => { this.relayToken = v; })
          Row({ space: 8 }) {
            Button('保存并连接').height(32).onClick(() => {
              const parsed: number = Number.parseInt(this.relayPortStr, 10);
              const port: number = (!Number.isNaN(parsed) && parsed > 0 && parsed <= 65535) ? parsed : 53320;
              lanhub.setRelayConfig(this.relayHost.trim(), port, this.relayToken.trim());
              this.applyRelayConfigJson(lanhub.getRelayConfigJson());
              this.showRelayPanel = false;
            })
            if (this.relayEnabled) {
              Button('仅局域网').height(32).backgroundColor('#DC2626').onClick(() => {
                lanhub.setRelayConfig('', 0, '');
                this.applyRelayConfigJson(lanhub.getRelayConfigJson());
                this.showRelayPanel = false;
              })
            }
            Button('收起').height(32).onClick(() => {
              this.showRelayPanel = false;
            })
          }
        }.width('92%').padding(12).backgroundColor('#EFF6FF').borderRadius(12).margin({ bottom: 8 })
      }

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
                  Text(`${p.os.toUpperCase()} · ${p.via_relay === true ? '服务器中继' : `${p.ip}:${p.port}`} · FP ${p.fp_short}`).fontSize(12).fontColor('#666666')
                  Text(`电量: ${p.battery_pct >= 0 ? p.battery_pct + '%' : '--'} | 消息: ${p.unread_notifications >= 0 ? p.unread_notifications : '--'}`).fontSize(12)
                  Row({ space: 8 }) {
                    Blank()
                    if (p.paired) {
                      Button('远程控制').height(30).enabled(p.connected).onClick(() => {
                        this.startRemoteControl(p);
                      })
                      Button('发图').height(30).enabled(p.connected).onClick(() => {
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
    }.width('100%').height('100%')
  }
}

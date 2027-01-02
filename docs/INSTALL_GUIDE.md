# Akatsuki Epinephrine ビルド・署名・導入・運用ガイド

対象：Akatsuki / Epinephrine `v20.0.2.211`（Windows 11 ARM64 22H2 / 26H2 `26300.10253` 実機検証済み WDDM 2.2 ディスプレイ・Adreno 642L GPU ドライバ）。
OS 本体の導入・再インストール・Wi-Fi 復元は [spacewar-woa/docs/install.ja.md](https://github.com/frost-1256/spacewar-woa/blob/main/docs/install.ja.md) を参照してください。

---

## 1. 前提条件

| 項目 | 必須要件 |
|---|---|
| プラットフォーム／UEFI | [frost-1256/Mu-Silicium](https://github.com/frost-1256/Mu-Silicium) `main`（BugCheck `0x101` IRM 修正 `200bed8` ＋ DSDT `v34b-akat`：`ACPI\AKAT0001`・`MMU1` 非表示）。必ず `fastboot boot Mu-spacewar.img` で RAM 起動すること（`fastboot flash` 禁止） |
| OS 設定 | BCD `testsigning=Yes`、旧公式 GPU（`VEN_QCOM&DEV_0A36`）を `ConfigFlags=1` で無効化、テスト証明書（公開鍵 `.cer` のみ）を端末の `LocalMachine\Root` と `LocalMachine\TrustedPublisher` へ登録 |
| GPU ファームウェア blob（非同梱） | Nothing 純正ファームウェアから抽出した `a660_gmu.bin` / `a660_sqe.fw` / `a660_zap.elf` を端末の `C:\Windows\System32\drivers\Firmware\Epinephrine\` へ配置（`v20.0.2.210` 以降の優先参照先。旧 `C:\Epinephrine\fw\` へのフォールバックあり） |
| PC 側ビルドツール | EWDK（ISO を `H:\` 等へマウント）、LLVM（`clang-cl`, `lld-link`）、Python 3.12（Turnip / DXVK ビルド時） |

---

## 2. ホストテスト・ビルド・テスト署名（PC 側）

EWDK ISO を `H:\` にマウントした状態で、リポジトリ直下から実行します。

```powershell
# 1. ホスト単体テスト（全 18 スイート + mdss_cold 1,881 件×2、端末接続不要）
python tools\test_read_w3c.py
cmd /c tools\smmu_test\build.cmd H
cmd /c tools\edid_test\build_mdss_cold.cmd H

# 2. Epinephrine.sys + epiumd.dll ARM64 Release ビルド（スタック検査・IRQ 配置検査込み）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_epinephrine.ps1 -Configuration Release

# 3. epiumd_vk.dll（D3D11 FL 12_0 / D3D11VA）＆ epiumd12_vk.dll（D3D12 FL 12_0）ARM64 ビルド
cmd /c src\epinephrine\umd_vk\build_epiumd_vk.cmd
cmd /c src\epinephrine\umd12_vk\build_epiumd12_vk.cmd

# 4. テスト署名（CurrentUser\My のテスト証明書）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sign_epinephrine.ps1 -Configuration Release
```

- `sign_epinephrine.ps1` 末尾の `signtool verify /pa` はホスト PC にテストルート証明書がないと終了コード 1 になりますが、`sign_exit[Epinephrine.sys/epiumd.dll/epinephrine.cat]=0` なら署名成功です。
- Mesa Turnip（`vulkan_freedreno.dll`）と DXVK のビルド手順は [src/turnip/README.md](../src/turnip/README.md) および [src/dxvk/README.md](../src/dxvk/README.md) を参照してください。

---

## 3. 実機への配備と強制バインド

### 3.1 KMD + `epiumd.dll` の強制バインド（`pnputil` 単体ではランク負けする）

`ACPI\AKAT0001` には Microsoft 署名 inbox `display.inf`（ランク `00FB2006`）も一致するため、テスト署名の Epinephrine（ランク `00FF0004`）は `pnputil /add-driver /install` だけでは Outranked になりバインドされません。

端末側の管理者 PowerShell で `UpdateDriverForPlugAndPlayDevicesW(..., "ACPI\AKAT0001", ..., INSTALLFLAG_FORCE)` により強制バインドします（`spacewar-woa` の `spacewar-apply.ps1` に内蔵済み）：

```powershell
powershell -ExecutionPolicy Bypass -File C:\spacewar-kit\spacewar-apply.ps1 `
  -Local -EpinephrineInf C:\Epinephrine\pkg\Epinephrine.inf
```

成功すると `ACPI\VEN_AKAT&DEV_0001&SUBSYS_IDP07325&REV_0118\0` が `Epinephrine Adreno 642L`（`Status=OK`）として動作します。

### 3.2 UMD / Turnip ICD の配置と AppContainer / LPAC 権限付与

テスト署名済みの `epiumd_vk.dll`、`epiumd12_vk.dll`、`vulkan_freedreno.dll`、および ICD マニフェスト `epinephrine_icd.arm64.json` を端末の `C:\Windows\System32\` に配置し、AppContainer（UWP：`*S-1-15-2-1`）と LPAC（Edge / WebView2 / 26H2 サンドボックス：`*S-1-15-2-2`）へ読み取り・実行 ACL を付与します（Turnip ICD 登録と ACL 設定は [src/turnip/install_vulkan_icd.ps1](../src/turnip/install_vulkan_icd.ps1) でも実行可能）：

```cmd
icacls C:\Windows\System32\epiumd_vk.dll /grant "*S-1-15-2-1:(RX)" "*S-1-15-2-2:(RX)"
icacls C:\Windows\System32\epiumd12_vk.dll /grant "*S-1-15-2-1:(RX)" "*S-1-15-2-2:(RX)"
icacls C:\Windows\System32\vulkan_freedreno.dll /grant "*S-1-15-2-1:(RX)" "*S-1-15-2-2:(RX)"
icacls C:\Windows\System32\epinephrine_icd.arm64.json /grant "*S-1-15-2-1:(R)" "*S-1-15-2-2:(R)"
```

---

## 4. 動作モードと安全機構

| 動作モード | レジストリ設定（`EpiWddmMode` は `Services\Epinephrine`、その他は `Device Parameters`） | 内容 |
|---|---|---|
| 表示専用（安全既定） | `EpiWddmMode=0` | 内蔵パネル表示、VSync、輝度制御 |
| 常時フル GPU WDDM（標準運用） | `EpiWddmMode=3`, `EpiW4bFlip=2`, `EpiGpuAuto=1`, `EpiDsiBoost=2`, `EpiDeepStandby=3`, `EpiDeepStandbyDelaySec=30` | 2 ストライク自動降格付き永続 WDDM 2.2、コールドブート自動 GMU 起動、60/90/120 Hz 非同期ゼロコピー MDP Flip、時間差 Deep Standby（30 秒後に GDSC 遮断→復帰） |
| 試験用ワンショット（W-3c〜W-5a） | `EpiWddmMode=2`, `EpiWddmProfile=2`, `EpiGpuProbe=0xBFFFFE80`, `EpiGpuProbe2=...` | 1 回のみ実行しハードアクセス前に自動クリア |

- UMD 設定（`C:\ProgramData\Epinephrine\umd.cfg`）：
  ```ini
  [umd]
  Versions=4
  VkApps=*
  D3d12Apps=
  ```
  - 既定では全プロセスの D3D11（`epiumd_vk.dll`）が Adreno を使用し、ネイティブ D3D12（`epiumd12_vk.dll`）は `D3d12Apps=` に列挙したプロセスのみ有効化されます（非対象プロセスは WARP へ退避）。
  - 起動時の実 GPU プローブ失敗時や実行中の `VK_ERROR_DEVICE_LOST` 発生時は自動で WARP（`d3d10warp.dll`）へ退避します。`ForceWarp=1` 指定でも即時 WARP へ戻せます。
- 2 ストライク自動降格：`EpiWddmMode=3` で 15 秒連続正常稼働するとストライクが 0 に戻り、2 回連続で起動失敗すると次回から表示専用モード（`WddmMode=0`）へ自動降格します。
- 温間再起動・Deep Standby（W-7a / W-7b-2）：TDR 復帰・0 nit OLED 消灯復帰・時間差 Deep Standby は Windows 11 22H2 / 26H2 双方で実機検証済みです。稼働中 POST ディスプレイドライバへのライブ PnP 置換は `dxgmms2` 側の不安定化を避けるため再起動を推奨します。

---

## 5. ドライバ固有のトラブルシューティング

| 症状 | 原因と対処 |
|---|---|
| `pnputil` で導入したのに Basic Display のまま | Microsoft 署名 `display.inf` にランク負けしている。§3.1 の `INSTALLFLAG_FORCE`（`spacewar-apply.ps1 -Local -EpinephrineInf ...`）で強制バインドする |
| ライブ更新後に GPU が動かず WARP になる | ライブ更新で GPU セッションが閉じるため。`fastboot boot Mu-spacewar.img` で 1 回コールドブートする |
| UWP / Edge が `epiumd_vk.dll` / `epiumd12_vk.dll` / Turnip を読み込めない | `System32` 配置ファイルへの `S-1-15-2-1:(RX)` / `S-1-15-2-2:(RX)`（および `epinephrine_icd.arm64.json` への `(R)`）権限不足、またはテスト署名漏れ（§3.2 参照） |
| 端末のカーネルダンプをホスト PC の WinDbg / `kd.exe` で開くと PC が落ちる | ホスト側の既知事象。ダンプ解析は Python 等の読み取り専用スクリプトで行う |

OS 起動・Wi-Fi・Bluetooth・タッチ・ADSP 側のトラブルは [spacewar-woa/docs/known-issues.ja.md](https://github.com/frost-1256/spacewar-woa/blob/main/docs/known-issues.ja.md) を参照してください。

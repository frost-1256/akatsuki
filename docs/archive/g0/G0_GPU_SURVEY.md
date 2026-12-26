# G0：GPU コア起動の机上調査（2026-11-07）

位置づけ：GPU 描画（構想文書 M2 以降）の最初の段階。ハードウェアには触れず、既存の資料だけで「GPU コアを動かすまでに何が要るか」「どこが危ないか」を確定させる。根拠には次の印を付ける。
- [P]：実測、またはコードで確かめたこと
- [I]：推定
- [U]：わかっていないこと

## 0. 結論（先に）

1. GPU コアを動かすための資料と部品は、ほぼ揃っている。
   - レジスタの配置：本家 Linux と、この機種の _CRS で突き合わせた。
   - ファームウェア：SQE、GMU、zap がある。
   - 起動手順：本家 Linux の a6xx を手本にできる。
   - qcdxkm を解析した GX 系レポートもある。
   - 公式ドライバ（qcdxkm）では、条件を絞れば GMU の起動までは成功している [P]。
2. 大きな壁は三つある。
   - **TrustZone の呼び出し**：zap シェーダの読み込み（PAS）と、SMMU アパーチャの設定。
   - **SMMU**：GPU からメモリへのアクセスは、すべて adreno SMMU を通る。
   - **GX のクロック供給**：qcdxkm でも、812 MHz では周波数リミッタが働いて止まった。
3. PEP0 の GPU0 の定義には、表示系のコンポーネントしかない [P]。GPU コア側の電源とクロック（GPU_CC、RSCC、PDC）は、ドライバが直接操作する前提になっている [I]。
4. デスクトップ（DWM）を実際に速くするには、D3D11 のユーザーモードドライバが必要になる。自作の道（Turnip は Vulkan）では、そこまでの距離が非常に長い。別の道として、qcdxkm を描画専用の GPU として使い、表示は Epinephrine が受け持つ構成がある（§7 B 案）。これは方針に関わるので、ユーザーが判断する。

## 1. ハードウェアの配置

| ブロック | 物理アドレス / 大きさ | 出所 |
|---|---|---|
| GPU（KGSL 3D0） | 0x03D00000 / 0x40000 | kodiak.dtsi、_CRS の GFX_REGS [P] |
| CX_MEM | 0x03D9E000 / 0x1000 | kodiak.dtsi [P] |
| CX_DBGC | 0x03D61000 / 0x800 | kodiak.dtsi [P] |
| GMU | 0x03D6A000 / 0x34000 | kodiak.dtsi [P]。qcdxkm は GFX_REG_CONT（0x03D60000 / 0x3F000）として 1 つに束ねてマップする（GX7）[P] |
| GPU_CC | 0x03D90000 / 0x9000 | kodiak.dtsi、_CRS の GPU_CC、GX7 [P] |
| RSCC | 0x03DE0000 / 0x10000 | kodiak.dtsi、_CRS の GPU_RSCC [P] |
| GMU_PDC | 0x0B290000 / 0x10000 | kodiak.dtsi、_CRS の GPU_PDC_REGS / SEQ_MEM [P] |
| adreno SMMU | 0x03DA0000 / 0x20000 | kodiak.dtsi [P]。Windows では MMU0 / MMU1（GPU0 の _DEP）のどちらかが持っている [I] |
| GPU 割り込み | GIC SPI 300 = GSIV 332（0x14C） | kodiak.dtsi、_CRS の GFX_INTERRUPT。Epinephrine に今割り当てられている IRQ 332 がこれにあたる [P] |
| GMU 割り込み | SPI 304（HFI）/ 305（GMU） | kodiak.dtsi [P]。_CRS にあるかは未確認 [U] |

- GPU は、本家 Linux の catalog の chip id 0x06030500（`qcom,adreno-635.0`、ADRENO_6XX_GEN4、GMEM 512 KB）にあたる [P]。
- 使うファームウェアは `a660_sqe.fw`、`a660_gmu.bin`、`a660_zap.mbn`（spacewar.dts でも同じ指定）[P]。
- 手元のファームウェアは `stock-rom/vx/firmware/` にある：`a660_sqe.fw`、`a660_gmu.bin`、`a660_zap.mdt` と `.b00`〜`.b02`。また qcdxkm は、GMU イメージを .sys の RVA 0x1A4540 に内蔵している [P]。

## 2. 電源とクロックの持ち主

- PEP0 の GPU0 の定義は、G0MD（コンポーネント 0）、G4MD（4）、G5MD（5）の 3 つだけ。中身はすべて表示系（disp_cc、MDSS の GDSC、MDP / EBI のバス帯域、eDP / DP の LDO）で、gpu_cc や gcc_gpu の名前は一つも出てこない [P]。
- このため、GPU コアの電源とクロックは PoFx からは要求できない。ドライバが _CRS の GPU_CC、RSCC、PDC を直接操作する設計になっている [I]（qcdxkm が GPU_CC+0x1534 などを直接読み書きしている事実、GX7 [P] と合う）。
- GCC 側のクロック（gcc_gpu_cfg_ahb、memnoc_gfx、snoc_dvm_gfx、ddrss_gpu_axi）の持ち主はわかっていない [U]。GCC は _CRS にないので、正規には触れられない。UEFI や他のドライバが既定で入れているかどうかも未確認。
- GX の電源（GDSC、VDD_GFX の電圧）は、GMU のファームウェアが RSCC / PDC を通して RPMh に投票する [P]（本家 Linux、GX8 §2.2）。ホストが直接入れるのは CX 側だけ。

## 3. 起動手順（本家 Linux の a6xx を手本にする）

| # | 段階 | 本家 Linux | TZ | 備考 |
|---|---|---|---|---|
| 1 | CX 側を立ち上げる | `a6xx_gmu_resume`：CX GDSC、GMU クロック（gmu 200 MHz、hub 150 MHz、cxo、axi、memnoc、ahb、smmu_vote） | – | GPU_CC を直接操作する。手順は gpucc-sc7280.c を参照 |
| 2 | secure init | `a6xx_gmu_secure_init`（A750 以降のみ） | (SCM) | A635 には不要 [P] |
| 3 | RPMh / PDC | `a6xx_rpmh_start`、`a6xx_gmu_rpmh_init`（PDC のシーケンスと RSC の設定） | – | qcdxkm にも同じ処理があるはず [I] |
| 4 | GMU を起動する | `a6xx_gmu_fw_load` → CM3_BOOT_CONFIG=2、HFI テーブルのアドレス、FENCE_RANGE、CM3_CFG=0x4052、chipid → FW_INIT_RESULT が 0xBABEFACE になるのを待つ | – | GMU 用のメモリは SMMU のストリーム 5 を通る [P] |
| 5 | HFI | INIT、性能表、帯域表、TEST、CORE_FW_START、性能の投票 | – | qcdxkm での 10-31 の失敗地点（GX22 / GX23）[P] |
| 6 | GX を入れる | OOB_GPU、または HFI で GX の電源を要求する | – | 812 MHz では周波数リミッタが働き、GX のクロックが届かない [P] |
| 7 | hw_init | SMMU アパーチャ（`qcom_scm_set_gpu_smmu_aperture(0)`）、hwcg、protect、GBIF | **SCM** | アパーチャ設定の SCM が使えなければ省略される（本家）[P] |
| 8 | SQE / CP | SQE の命令を読み込む、リングバッファ、CP_SQE_CNTL=1、CP_ME_INIT | – | ここで初めて「GPU が命令を実行する」 |
| 9 | 安全モードを解除する | zap の PAS 読み込み（`qcom_mdt_load` + `qcom_pas_auth_and_reset(13)`）→ CP_SET_SECURE_MODE 0 | **SCM** | 量産機では zap が必須。ない場合の SECVID_TRUST_CNTL=0 は拒否される見込み [I] |

## 4. qcdxkm から得ている実績（GX 系レポート）

- GMU の起動は、ACD をオフにし、最初の性能レベルを 315 MHz（表の 2 番目）に下げると、最後（HFI START）まで成功した（KD 第 8 セッション）[P]。この機種で GMU ファームウェアが動くことは証明済み。
- 812 MHz（表の 7 番目）では、GPU_CC+0x1534 の bit0（周波数リミッタ）が立つ。すると OOB 要求 0 の ACK が来ず、GMU の起動が失敗する [P]。GX のブランチクロックと SPTPRAC はクロックオフのまま [P]（GX7 / GX8）。
- GMU の起動が成功した後も、qcdxkm の StartDevice は別の箇所で失敗した [P]。原因はわかっていない [U]。
- 0x101（CPU 同士の待ち合いで止まる）は、qcdxkm の連続メモリ確保の段階でも起きた [P]。Epinephrine の明るさ処理は 1 ページの連続メモリ確保を使っており、今のところ問題は出ていない [P]。それでも、大きな確保やマッピングの変更には注意する。

## 5. 壁と危険（重い順）

1. **TZ の呼び出し**：zap の PAS 読み込みと SMMU アパーチャの設定。
   - Windows には、ドライバが SCM を呼ぶための公開 API がない [I]。
   - 自分で SMC を出すと、QcTrEE / qcscm との競合が起き、Hyper-V の介在もありうる [U]。
   - qcscm は「気軽に戻さない」と決めている（ユーザーの方針）。
   - zap がないと安全モードを抜けられず、CP は普通のメモリを読めない見込み [I]。
2. **SMMU**：GPU からのアクセスはすべて adreno SMMU を通る。Windows では SMMU ドライバ（MMU0 / MMU1）がこれを持っていると見られる [I]。
   - 自分でコンテキストを組むと、持ち主と競合する。
   - バイパスで使えるかどうかはわかっていない [U]。
   - 表示（MDSS）は物理アドレスのまま動いている。ただし、これは別の SMMU のストリームの話 [P]。
3. **GX のクロック供給と周波数リミッタ**：低い周波数なら通ることはわかっている。正式なレジスタの意味はわかっていない [U]。
4. **電源が落ちたブロックへのアクセス**：GPU_CC、GMU、GPU のレジスタを、クロックや電源が入る前に読むと、バスが固まる（同期外部アボート）おそれがある [I]。読み取りだけでも安全とは限らない。
5. **0x101**：大きなメモリ操作や、TLB フラッシュを伴う操作で起きる可能性がある [I]。

## 6. G1 案（実機での最初の一歩）

- **G1a：GPU_CC の状態を読む。** CX GDSC、GX GDSC、GMU の CBCR、0x1534 を、ブレッドクラム付きで 1 回だけ読む。読むだけなので書き込みはしないが、§5.4 の危険がある。止まった場合は再起動で戻る。
- **G1b：CX 側を立ち上げる。** 本家 Linux の gpucc-sc7280 の手順で CX GDSC と GMU のクロックを入れ、GMU のレジスタを読み返す。
- **G1c：GMU を起動する（315 MHz 相当）。** HFI まで。qcdxkm で成功した条件に合わせる。
- **G2 以降**：zap / SMMU の壁（§5.1 と §5.2）を越える方法を決めてから進む。

## 7. 方針の分かれ道（ユーザーが判断する）

| 案 | 内容 | 長所 | 短所 |
|---|---|---|---|
| A：自作（構想どおり） | Epinephrine を本格的な WDDM ドライバに育て、Turnip（Vulkan）につなぐ。D3D は DXVK、または Mesa の D3D10 UMD（gallium d3d10umd）を使う | オープンで、権利面がきれい。手順を自分で説明できる | 年単位。TZ / SMMU の壁を自分で越える必要がある。DWM が速くなるのは最後 |
| B：組み合わせ | 描画は qcdxkm（描画専用アダプタとして）、表示は Epinephrine が受け持つ。Windows には、表示専用アダプタと描画専用アダプタを組み合わせる仕組みがある [I] | 公式の D3D11/12 UMD がそのまま使えるので、DWM とアプリが GPU で描ける可能性がある。zap と SMMU も公式が処理する | qcdxkm は表示と描画を 1 つのノードで扱う。表示を持たない構成で動くかどうかはわかっていない [U]。既知の起動失敗（リミッタ、StartDevice、0x101）もそのまま残る。「qcdxkm の改造は止める」という過去の決定との関係も整理が要る |

おすすめ：A の G1a〜G1c（GMU の起動まで）は、どちらの案にも役立つ観測になる。B を選ぶ場合でも、GX のクロックと GMU の挙動を自分で確かめたことは、qcdxkm の失敗を切り分ける材料になる。

### 7.1 決定（2026-11-07）：A

ユーザーの判断で A（自作のオープンソース KMD）に決めた。B（qcdxkm を描画専用で使う案）は取らない。

クリーンルームの方針：
- 本家 Linux（GPL）は、レジスタの位置や手順の順番といった**事実を調べるため**にだけ使う。コードは写さない。Epinephrine は MIT のまま保つ。
- qcdxkm の解析レポート（GX 系）は、**どこで失敗するか、どこが危ないか**を知るためにだけ使う。コードや手順の出どころにはしない。

## 8. G1a の実装（v24、20.0.2.24）

`src/epinephrine/epi_gpu.cxx`（MIT）。読むだけで、書き込みはしない。既定では動かない。

- 起動：`Device Parameters\EpiGpuProbe` を 0 以外にする。ハードウェアに触る前に 0 に戻して書き込みを確定（flush）するので、止まっても次の起動では繰り返さない。
- 順番：
  1. GCC（0x100000）の GPU 用ブランチクロック 4 つ（0x71004 `GPU_CFG_AHB`、0x7100C、0x71018、0x71154）を読む。GCC は常にクロックが入っている。`GPU_CFG_AHB` は本家 Linux が「常に ON」にしているクロック。
  2. `GPU_CFG_AHB` の CBCR bit31（CLK_OFF）が 0 のときだけ、GPU_CC（0x3D90000）の 20 個のレジスタを読む。PLL0/1 の MODE、GX/CX の GDSCR、各 CBCR、GMU/HUB の RCG、0x1534（リミッタの状態）、0x5000 が対象。0x153C（リミッタの解除）は読まない。
- ブレッドクラム：読む直前ごとに `Device Parameters\EpiGpuProbeStep` に番号を書いて flush する。番号の意味は、0x1xx が GCC、0x2xx が GPU_CC の何番目か、0xFFFF が最後まで戻ったこと。
- 結果は EpiDiag に書く：`GpuProbeStatus`（0 完了、1 無効、2 _CRS に GPU_CC がない、3 メモリ不足、4 マップ失敗、5 `GPU_CFG_AHB` が OFF なので GPU_CC は読まなかった）、`GpuProbe`（{物理アドレス, 値} の組）、`GpuProbeText`。

### 8.1 G1a の結果（2026-11-07、v24）

最後まで読めた。固まらなかった（`EpiGpuProbeStep=0xFFFF`、`GpuProbeStatus=0`）。

| レジスタ | 値 | 読み方 |
|---|---|---|
| GCC `GPU_CFG_AHB` (0x71004) | 0x00000009 | ON。このため GPU_CC が読めた |
| GCC `GPU_MEMNOC_GFX` (0x7100C) | 0x80004221 | 有効にはなっているが OFF（CLK_OFF） |
| GCC `GPU_SNOC_DVM` (0x71018) | 0x80000001 | 有効にはなっているが OFF |
| GCC `DDRSS_GPU_AXI` (0x71154) | 0x00300001 | ON |
| PLL0 / PLL1 MODE | 0 / 0 | 両方とも停止、ロックしていない |
| GX GDSCR / CX GDSCR | 0x00222001 / 0x00222001 | SW_COLLAPSE=1、PWR_ON=0。**両方とも電源が落ちている** |
| `cx_gmu` / `gx_gmu` | 0x80006221 / 0x80000000 | OFF（cx_gmu は有効になっているが、CX GDSC が落ちているので止まっている） |
| GMU RCG CMD | 0x80000000 | ROOT_OFF |
| HUB RCG CMD/CFG | 0 / 0 | XO を分周なしで使っている |
| `hub_aon` | 0x00000001 | ON |
| `ahb` / `crc_ahb` / `cxo_aon` | 0 | OFF とは出ていない |
| `cxo`、`hub_cx_int`、`cx_snoc_dvm`、`sleep`、`hlos1_vote_smmu` | bit31=1 | OFF |
| 0x1534（リミッタ） | 0 | 立っていない |

まとめ：
- GPU コアは完全に冷えた状態にある。CX と GX のどちらの電源も落ちていて、GMU のクロックも PLL も止まっている。UEFI も他のドライバも、GPU コアには触れていない。
- GPU_CC への読み取りは安全だった（`GPU_CFG_AHB` が ON だったため）。
- G1b（CX GDSC を入れ、GMU クロックを有効にする）は、まっさらな状態から始められる。

### 8.2 G1b：CX 側の電源投入テスト（v25、20.0.2.25、`EpiGpuProbe` bit1）

`epi_gpu.cxx` の `EpiGpuCxTest`。書き込むのは GPU_CC だけ。GCC の投票、PLL、TZ、SMMU には触らない。GMU と HUB の RCG は、リセット直後と同じ XO（19.2 MHz）のまま使う。

手順：
1. CX GDSC の SW_COLLAPSE を外し、PWR_ON を待つ。
2. ahb、cxo、cx_gmu、hub_cx_int、hlos1_vote_smmu の各 CBCR の enable を立てる。
3. GMU のレジスタを読む。
4. CBCR と GDSCR を元の値に戻す。

結果（2026-11-07）：成功した。固まらず、元の状態に戻った（`GpuCxStatus=0`）。
- CX GDSC は 10 µs 以内に ON になった。GDSCR は 0x00222001 から 0xF8222000、GDS_HW_CTRL は 0x5FF4 から 0x80001FE0 に変わった。
- 5 つのブランチがすべて動いた（CLK_OFF=0）。GMU の RCG の ROOT_OFF も外れた。
- GMU のレジスタ：
  - CM3_SYSRESET=1：CM3 はリセットで止まったまま。起動前としては正しい。
  - FW_INIT_RESULT=0。HFI_CTRL_STATUS=0。
  - SPTPRAC_PWR_CLK_STATUS=0xC0：GX_HM の GDSC もクロックも OFF。
  - RPMH_POWER_STATE=0xF。
- GMU の常時カウンタ（AO counter）は進んでいた（0x408E4 から 0x4759A）。GMU のクロックと CX のバスは生きている。
- 元に戻したあとの値：GDSCR=0x00222001、HW_CTRL=0x5FF4。G1a のときと同じ。

次（G1c、GMU の起動）の前に調べること：
- GMU は adreno SMMU（0x3DA0000）のストリーム 5 を通してメモリを使う（`iommus = <&adreno_smmu 5 0x400>`）。HFI のキューやログのバッファを GMU に見せるには、この SMMU を誰が持っていて、どう設定するかを先に決める必要がある（§5.2）。
- RSCC と PDC の初期化（rpmh_start）は、AOSS や RPMh とのやり取りになる。どこまで安全に書けるかを、机の上で確認する。

## 9. G1c の前の机上調査（2026-11-07）

### 9.1 adreno SMMU（MMU1）の持ち主

- DSDT v33-akat の `\_SB.MMU1`（`QCOM0A09`、UID 1）が adreno SMMU を受け持っている。_CRS は 0x3DA0000 / 0x20000 [P]。
- スマホ上では **qcsmmu.sys（Qualcomm 製）** が `ACPI\VEN_QCOM&DEV_0A09...` として動いている（Status OK）[P]。もう 1 つの ` ` は MMU0（apps SMMU）。
- `IMM0`/`IMM1`（`QCOM068F`）には qciommu.sys が付いている [P]。
- **MMU1 を _DEP に持っているのは GPU0 だけ**（行 13522–13523：MMU0、MMU1、IMM0、IMM1、PEP0…）[P]。MMU0 は多くのデバイスが使っている。
- IORT はない（HKLM\HARDWARE\ACPI に DSDT、FADT、RSDT、SSDT だけ）[P]。Windows 標準の DMA リマップではなく、Qualcomm のドライバが SMMU を握る構成になっている。
- GMU はストリーム 5 を使う（`iommus = <&adreno_smmu 5 0x400>`）。GMU のファームウェアは決まった IOVA を前提にしている（0x60000000 から始まる uncached 領域、HFI と log のバッファ）[P]。このためバイパスでは動かせず、変換テーブルが必要になる。
- adreno SMMU 自体も、GPU_CC の `hlos1_vote_gpu_smmu` と CX の電源の内側にある [I]。G1a の時点ではこのクロックが OFF だったので、qcsmmu は今は MMU1 を実際には動かしていないと考えられる [I]。

選択肢：

| 案 | 内容 | 評価 |
|---|---|---|
| S1：自分で持つ | MMU1 を Windows から外し（DSDT で GPU0 の _DEP から MMU1 を抜き、MMU1 の _STA を 0 にする）、Epinephrine が SMMU-500 のコンテキストバンクを自分で設定する。手本は本家 Linux の arm-smmu（qcom の adreno-smmu 向け対策を含む）で、事実だけを使う | オープンな方針に合う。MMU1 を使うのは GPU0 だけなので、他への影響は小さい。ハイパーバイザが SMMU の一部の書き込みを横取りする可能性があり、それを確かめる必要がある [U] |
| S2：qcsmmu を使う | qcsmmu / qciommu のインターフェースを解析して呼ぶ | プロプラ依存が残る。解析も必要になる。方針に合わない |

おすすめは S1。注意点として、MMU1 をデバイスマネージャーで無効にするだけだと、_DEP が満たされず GPU0（Epinephrine）が起動しなくなるおそれがある [I]。外すときは DSDT（v34）でまとめて変える。

### 9.2 RSCC と PDC

- A635 は a660 ファミリーに入る。本家 Linux では、この場合 `pdc_in_aop = true` になり、**PDC の TCS コマンドは AOP（ファームウェア）側が設定済み**として書かない [P]。
- このためドライバが書くのは次の範囲だけ：
  - GPU PDC（0xB290000、_CRS にある）：`PDC_GPU_SEQ_START_ADDR = 0` と `PDC_GPU_ENABLE_PDC = 0x80000001` の 2 つ。
  - RSCC（GPU 専用の RSC。kodiak では "rscc" リソース。DSDT の _CRS では 0x3DE0000 / 0x10000）：約 20 個の初期化値（シーケンスメモリと TCS 設定）。そのあと rpmh_start（`RSCC_CONTROL_REQ` を立てて ACK と SEQ_BUSY を待つ）。
- どちらも GPU 専用のブロックで、他のサブシステムの投票には触れない [I]。実際に電圧（GX/CX のレール）を投票するのは、GMU のファームウェアが動き出してから [I]。
- GMU に渡す ARC レベル表（gfx.lvl、cx.lvl、mx.lvl）は、cmd-db から読む。cmd-db は予約メモリ 0x80860000 / 0x20000 にあり、読むだけで済む [P]。形式は本家 Linux の cmd-db.c で確認する（事実だけ）。

### 9.3 G1c の分け方（案）

1. **G1c-0（読むだけ）**：cmd-db からレベル表を読む。G1b と同じ手順で CX を入れ、RSCC と GPU PDC の現在値を読む。
2. **G1c-1（DSDT v34）**：MMU1 を Windows から外す（S1）。Epinephrine から adreno SMMU を読めるかを確かめる。
3. **G1c-2**：SMMU のコンテキストバンク（ストリーム 5）、RSCC と PDC の初期化、GMU ファームウェアの読み込み、CM3 の起動。`FW_INIT_RESULT` に 0xBABEFACE が出るまで。

### 9.4 G1c-0 の結果（v26 / v27、2026-11-07）

- **v26（`EpiGpuProbe=7`）：スマホが再起動した。** ブレッドクラムは `0x338` で、GPU PDC の `GPU_ENABLE_PDC`（0xB294500）を最初に読んだところだった。cmd-db、GMU、RSCC の読み取りは、その前に終わっていた。
  - 固まったのではなく再起動したので、ハイパーバイザの stage-2 保護（HLOS に GPU PDC が見せられていない）の可能性が高い [I]。
  - **GPU PDC（0xB290000）には触らない。** v27 では、bit3 を立てたときだけ読むようにした。
- **v27（`EpiGpuProbe=7`、PDC なし）：成功した。** `GpuProbeStatus=0`、`GpuCxStatus=0`、`CmdDbStatus=0`。
- **cmd-db**（0x80860000、magic `db30030c`、version 1）が読めた。ARC（slave 3）のおもな値：

| リソース | アドレス | レベル（vlvl） |
|---|---|---|
| gfx.lvl | 0x30050 | 0, 64, 128, 192, 224, 256, 320, 384, 416 |
| cx.lvl | 0x30000 | 0, 16, 64, 128, 192, 256, 384, 416 |
| mx.lvl | 0x30010 | 0, 16, 64, 128, 192, 224, 256, 320, 384, 416, 432 |

  `gmxc.lvl` はない。本家 Linux では、その場合 GX の 2 つ目の投票に mx.lvl を使う [P]。VRM（slave 4）に `vrm.gfx`（0x42a00）がある。
- **RSCC**（0x3DE0000、CX を入れた状態で読んだ）：
  - 一部はすでに設定されていた。`PDC_SEQ_START_ADDR=0x4520`、`MATCH_VALUE_LO/HI=0x4510/0x4514`、`PDC_SLAVE_ID=1` で、本家 Linux の初期化値と同じ。HIDDEN_TCS の ADDR には 0x82204514 と 0x82204510 が入っていた。
  - `RSC_STATUS0_DRV0=0`。
  - `SEQ_MEM_0..5=0`：シーケンスはまだ読み込まれていない。
  - TCS0〜3 の STATUS はどれも 1（空き）。
  - GMU 側の `RSCC_CONTROL_REQ/ACK` は 0 / 0。
- 意味すること：
  - G1c-2 では、PDC に書かずに RSCC の初期化と rpmh_start だけを試す。a660 ファミリーでは PDC を AOP が持っているので、それで足りるかを確かめる [U]。
  - GMU に渡す ARC の投票表は、この cmd-db から作れる。

### 9.5 G1c-1 結果（2026-11-08、v34-akat、Epinephrine v28、`EpiGpuProbe=0x10`）

- v34 で MMU1 が隠れ、qcsmmu が adreno SMMU を掴んでいない状態で、CX 窓の中から読んだ。リセットなし（Step 0xFFFF、GFSR 0）。
- `sCR0=0x002C0406`：CLIENTPD=0（SMMU 有効）、GFRE/GFIE=1、**USFCFG=1**（どの SMR にも当たらないストリームはバイパスでなくフォールト）。上位 0x2C0000 は未解読。
- `IDR0=0x4C017E06`：S1TS=1・S2TS=0（ステージ 1 のみ）、SMS=1（ストリームマッチ）、NUMIRPT=1、NUMSIDB=15、**NUMSMRG=6**。
- `IDR1=0x30000007`：4KB ページ、NUMPAGENDXB=3（グローバル 16 ページ = 64KB、コンテキストバンクは 0x3DB0000 から）、NUMS2CB=0、**NUMCB=7**。
- `IDR2=0x5511`：IAS/OAS とも 36 ビット、UBS=64 ビット、AArch64 4KB と 64KB の表形式に対応。
- `IDR7=0x24`：r2p4（SMMU-500）。
- SMR0〜5 はどれも 0（VALID なし）。S2CR は意味のない初期値。**誰もストリームを設定していない**。
- 意味すること：
  - 今のままでは GMU（ストリーム 5）の DDR アクセスはすべてフォールトする。
  - G1c-2 では SMMU を自分で設定する。SMR0 に ID 5 / マスク 0x400、S2CR0 を CB0 への変換、CB0 に AArch64 4KB のステージ 1 表を置いて GMU の IOVA（0x60000000〜）を自前のメモリに張る。
  - ハイパーバイザ（ステージ 2）がこの SMMU への書き込みを許すかは未確認 [U]。最初は sCR0 を変えずに SMR/S2CR/CB0 だけ書き、読み戻しで確かめる。

### 9.6 G1c-2a 実装メモ（手作業で実装する）

G1c-2a（adreno SMMU の書き込みと読み戻し）は手で実装する。2026-11-08 に Claude で実装しようとしたが、途中で止まった。この節では、既存のプローブの枠組みへの組み込み方と、テストの約束事だけを書く。SMMU の設定内容は §9.5 の方針どおりで、事実の出典は下の参照に限る。

- 組み込み先：`src/epinephrine/epi_gpu.cxx`
  - `EpiGpuCxTest` の「3a. G1c-1」の直後に入れる。ここなら GMU レジスタの読み取りが済んでいて、CX GDSC とブランチが ON の状態になっている。
  - 有効にするフラグは `EpiGpuProbe` の bit5（0x20）。CX 窓を開く条件 `flags & 0x16` は 2 か所ある（GPU_CC を RW でマップする条件と、`EpiGpuCxTest` を呼ぶ条件）。両方を `0x36` にする。
  - ブレッドクラム（`EpiGpuProbeStep`）は 0x360〜0x36F を使う。これは未使用。書き込みのたびに 1 ステップ進める。リセットしたら、次の起動で最後のステップを読めば、どの書き込みで落ちたかがわかる。
  - 結果は EpiDiag に `GpuSmmuW`（REG_BINARY）として、「元の値・書いた値・読み戻した値」の並びで置く。PC 側で解読しやすい。主要な値は `GpuCxText` にも `EpiCat` で足す。
  - `Sample/SampleDisplay.vcxproj` の DriverVer を上げる。20.x の範囲を守る（例：20.0.2.29）。
- テストの約束事：
  - 全体：
    - sCR0 には書かない。
    - GMU の CM3 は reset のまま（`cm3_sysreset=1`）にする。GX も OFF のまま。この 2 つで、SMMU を通るアクセスが起きない状態を保つ。
    - 元の値を全部読んでから書く。書いたらすぐ読み戻す。最後は逆順で元の値に戻す。
  - CX 窓を閉じるところ：
    - CX GDSC を落とすと、SMMU の状態も消えるはず [U]。G1c-2a の最後には CX GDSC を落としたあと、もう一度 CX を ON にして SMR0 を読み、値が消えたかを確かめる。消えたかどうかは、そこで初めてわかる。
    - コンテキストバンクのフォールト割り込みは有効にしない（ハンドラがないため）。
  - リスク：
    - リスクは GPU PDC のときと同じ種類で、ハイパーバイザのステージ 2 で止められる可能性がある [U]。落ちたらブレッドクラムで位置を特定し、その書き込みは打ち切る。
    - 実機で走らせるのは毎回 1 回だけ（ワンショットで、`EpiGpuProbe` は自動で 0 に戻る）。
- 参照（事実のみ。コードは持ち込まない）：Arm IHI 0062 SMMU Architecture Specification v2（グローバル空間 0/1、コンテキストバンク）、Arm SMMU-500 TRM（r2p4）、本家 Linux `drivers/iommu/arm/arm-smmu/arm-smmu.h` と `arm-smmu-qcom.c`（adreno SMMU の扱い）、`kodiak.dtsi` の `adreno_smmu` と GMU の `iommus`。

### 9.6.1 G1c-2a の実装（v29、20.0.2.29、実機未実行）

`EpiGpuProbe=0x20`（bit5）で単独実行できる。既存の bit6（GMU TCM ロード）も保持し、CX 窓を開くマスクは両方のビットを含む `0x76` にした。ワンショットの解除・flush は既存どおり。

- `EpiSmmuWriteTest` を G1c-1 の直後に追加。CM3_SYSRESET=1、GX GDSC の collapse、SMMU クロック ON、§9.5 と同じ IDR0/1/2/7 を確認する。全 SMR の VALID と全 CB の SCTLR.M/CFIE/CFRE が 0 でなければ書かない。CX が最初から ON の場合も試験しない。
- 書く順番は CB0 SCTLR（0x106：M/CFIE/CFRE は 0）、CBAR0（0x1F300）、CBA2R0（1：AArch64）、S2CR0（0：変換先 CB0）、SMR0（0x84000005：ID 5、mask 0x400、VALID）。全対象の元の値を先に読み、各書き込みを即時読み戻しする。不一致なら後続の設定を止め、書いた対象すべてを逆順で復元・読み戻しする。sCR0 は書かない。
- ページテーブルは作らず、CB0 の変換も開始しない。これは書き込み可否の試験であり、GMU メモリをマップする `EpiSmmuMap/Unmap` や、運用用の `EpiSmmuEnable/Disable` ではない。それらには別途、表の確保、キャッシュ整合性、TLB 無効化と同期の実装が必要。
- ブレッドクラム：`0x35E` は事前確認、`0x360..364` は上記順の書き込み、`0x365..369` は逆順の復元。CX collapse 完了後、`0x36A` で再投入し、`0x36B..36F` で 5 ブランチを有効化、`0x35F` で SMR0 を読む。各 CX 窓の後始末は `0x341..345` でブランチを逆順復元、`0x346` で GDSCR を復元する。
- **電源断で値が消えるかは未確定 [U]。** SMR0 は電源断の前に元に戻してある。そのため、再投入後が 0 でも、試験値が電源断によって消えた証拠にはならない。復元後の値と再投入後の値を別々に記録する。

EpiDiag の診断形式：

| 値 | 内容 |
|---|---|
| `GpuSmmuW` (REG_BINARY) | 上記書き込み順の 5 レコード、各 5 DWORD（little endian）：SMMU ベースからのバイト offset、元の値、設定予定値、即時読み戻し値、復元読み戻し値。合計 100 バイト。未実行フィールドは 0、必ず status と併読する |
| `GpuSmmuWStatus` | 0 完了、1 map 失敗、2 CM3/GX/クロックの前提不成立、3 ID/layout 不一致、4 既存 stream/context あり、5 書き込み不一致、6 復元不一致、7 SMMU 試験未到達 |
| `GpuSmmuWCycleStatus` | 0 再投入後の読み取りと再 collapse 完了、1 再投入 timeout、2 branch timeout、3 map 失敗、4 最終 collapse timeout、7 再投入試験未到達 |
| `GpuSmmuWAfterSmr0` | 再投入後の SMR0。未取得は 0xFFFFFFFF |
| `GpuCxStatus` | 従来値に加え、14 最初から CX が ON（試験せず）、15 再投入試験失敗。SMMU 自体の成否は `GpuSmmuWStatus` を見る |

主要値は `GpuCxText` にも残す。文字列バッファを 3072 WCHAR に広げ、既存の GMU 診断と同時に記録できるようにした。ARM64 Release のコンパイル・リンク、INF 検査、カタログ生成が成功（エラー・警告なし）。実機には配布・実行していない。

レジスタ定義の照合元（事実のみ、コードは取り込んでいない）：[本家 arm-smmu.h](https://github.com/torvalds/linux/blob/master/drivers/iommu/arm/arm-smmu/arm-smmu.h)、[adreno SMMU の扱い](https://github.com/torvalds/linux/blob/master/drivers/iommu/arm/arm-smmu/arm-smmu-qcom.c)。ハイパーバイザによる書き込み許可と実機の読み戻し結果は未検証 [U]。

### 9.7 G1c-2b 結果（2026-11-08、v34-akat、Epinephrine v29、`EpiGpuProbe=0x40`）

- ファームウェア：stock vendor の `a660_gmu.bin`（55,256 バイト、SHA-256 6bb9360a…）。Adreno 635 は a660 のファームウェアを使う。
  - 先頭の 11 ブロックは size 0 の領域記述。そのうち 2 つは type 7（0x60000000 と 0x60001000、各 0x1000）。
  - データを持つのは 4 ブロック：
    | ブロック | GMU アドレス | サイズ | 中身 |
    |---|---|---|---|
    | blk11 | 0x0 | 0x1DC | ITCM、ベクタテーブル。先頭は初期 SP = 0x10007F80 |
    | blk12 | 0x4000 | 0xD4CC | icache、**コード本体。SMMU 経由** |
    | blk13 | 0x10007F98 | 0x28 | DTCM |
    | blk14 | 0x10007FDC | 0x18 | DTCM。CORE_FW_VERSION = 0x30010008 を含む |
- 結果：GpuFwStatus 0。リセットなし。
  - ITCM 0x1DC バイトと DTCM 0x40 バイトを書き、読み戻しの不一致は 0。
  - `CORE_FW_VERSION` は書く前が 0x9E58CE6C（TCM のごみ）、書いた後は **0x30010008**（v3.1.8）。
  - CM3 は reset のまま（`cm3_sysreset=1`）。CX は元どおり落ちた。
- 意味すること：
  - CX 窓の中で、GMU の TCM は AHB から読み書きできる。
  - CM3 を起動するには、icache（IOVA 0x4000）に blk12 を置いて SMMU で対応付ける必要がある。0x60000000 の dummy 領域も同じ。
  - バージョンが 0x20010004 より大きいので、起動完了の判定は `(FW_INIT_RESULT & 0x1FF) == 0x100` になる（0xBABEFACE ではない）。

### 9.8 SMMU API と CM3 起動プローブ（v30、実機未実行）

Map/Unmap・Enable/Disable・QueryFault と、bit7（0x80）の CM3 起動・停止プローブを実装した。API の契約、領域配置、診断値、検証結果は [G1C_SMMU_GMU_API.md](G1C_SMMU_GMU_API.md) を参照。PDC/RSCC 初期化と HFI メッセージは初版では省略しており、実機の起動成功は未確認 [U]。

### 9.9 G1c-2a / G1c-3 の実機結果（2026-11-08、v34-akat）

**G1c-2a（v30、`EpiGpuProbe=0x20`）**：`GpuSmmuWStatus=6`。書き込みはすべてハイパーバイザに止められずに通った [P]。

| レジスタ | 元の値 | 書いた値＝読み戻し | 復元 |
|---|---|---|---|
| CB0 SCTLR | 0x31A56116 | 0x106 | OK |
| CBAR0 | 0 | 0x1F300 | **0x1F300 のまま** |
| CBA2R0 | 0 | 1 | OK |
| S2CR0 | 0x1BFA5BFF | 0 | OK |
| SMR0 | 0 | 0x84000005 | OK（0） |

CBAR0 が 0 に戻らないのは、stage 1 しかない SMMU で TYPE=0（stage 2）を受け付けないためと見られる [U]。害はない。

**G1c-3（`EpiGpuProbe=0x80`）**：読み戻しの不一致を 1 つずつ潰した。

| 版 | 止まった場所 | 書いた値 → 読み戻し | 対処 |
|---|---|---|---|
| v30 / v31 | GMU setup[0] `AO_HOST_INTERRUPT_MASK`（0x23B06） | 0xFFFFFFFF → 0x3F（リセット時から 0x3F） | 比較マスク 0x3F |
| v32 | SMMU CB0 `TCR2`（ステップ 0x503） | 0x38011 → 0x38071（bit5/6、TBI0/TBI1 [U] が 1 固定） | 比較マスク 0xFFFFFF9F |
| v34 | SMMU CB0 `SCTLR`（ステップ 0x50D） | 0x1127 → 0x0127（bit12 ASIDPNE が RAZ） | 比較マスク 0xFFFFEFFF |
| **v35** | **CM3 解放後の時間切れ**（status 7） | — | — |

- その他の実測：`GMU2HOST_INTR_MASK`（0x1F993）は 32 ビットすべて読み戻せる。リセット時の値で 0 以外だったのは `CM3_CFG=0x4052`、`PWR_COL_INTER_FRAME_CTRL=0x09C40402`。
- **v35（3312b49）：SMMU が有効になり、CM3 が解放され、ファームウェアが動いた** [P]。
  - `FW_INIT_RESULT=0x800`（期待値は `(x & 0x1FF) == 0x100`）。`FW_BUSY=0`、`GMU2HOST_INTR_INFO=0x4`、`AO_HOST_INTR=0`、`GENERAL_0=0x30000009`、`GENERAL_1=0`。
  - SMMU の `FSR=0x400`：FORMAT フィールドだけで、fault ビットは 0。icache（IOVA 0x4000）からの命令取り込みも、ログ領域への書き込みも、SMMU 越しに通った。
  - ログ領域（IOVA 0x60004000）に 16 バイトの記録が 4 件。形式は `{ID, タイムスタンプ, 番号, 値}` と見られる [U]：(0x21, 0xCF6FC9, 1, 0)、(0x23, 0xD126D8, 1, 0xDEADBA55)、(0x23, 0xD131DD, 2, 0xDEADBA55)、(0x21, 0xD13759, 3, 0x1264)。19.2 MHz とすると約 6 ms で止まっている。
  - 後片付け（CM3 を reset、SMMU Disable、CX を落とす）はすべて成功。
  - 足りない候補：RSCC の初期化、`GMU_RPMH_CTRL`、GMU のクロック（§9.10）[U]。

### 9.10 RSCC / RPMh の手順（本家 Linux、a660 ファミリー）

事実の出典は本家 Linux の `a6xx_gmu.c` と `a6xx_gmu.xml`。行番号は手元の参照コピーのもの。コードは持ち込まない。

- **`a6xx_rpmh_start`（620 行）は初回の起動では何もしない。** `GMU_STATUS_PDC_SLEEP` が立っているときだけ動き、それを立てるのは `a6xx_rpmh_stop`（673 行）だけ。初回に効くのは、プローブ時に 1 回呼ばれる `a6xx_gmu_rpmh_init`（681 行、呼び出しは 2530 行）[P]。
- **`a6xx_gmu_rpmh_init`**：RSCC のベースは 0x3DE0000（kodiak.dtsi の "rscc"）。オフセットは dword 単位で、バイト位置は ×4。

| 順 | レジスタ（dword） | バイト | 値 | 実機の値（v27） |
|---|---|---|---|---|
| 1 | `GPU_RSCC_RSC_STATUS0_DRV0`（0x0004） | +0x010 | 0x01000000（SDE のクロックゲーティング無効化） | 0 |
| 2 | `RSCC_PDC_SLAVE_ID_DRV0`（0x000B） | +0x02C | 1 | 1（設定済み） |
| 3, 4 | `HIDDEN_TCS_CMD0_DATA` / `ADDR`（0x000E / 0x000D） | +0x038 / +0x034 | 0 / 0 | ※ |
| 5, 6 | 同 +2（0x0010 / 0x000F） | +0x040 / +0x03C | 0 / 0 | ※ |
| 7, 8 | 同 +4（0x0012 / 0x0011） | +0x048 / +0x044 | 0x80000000 / 0 | ※ |
| 9 | `RSCC_OVERRIDE_START_ADDR`（0x0100） | +0x400 | 0 | |
| 10 | `RSCC_PDC_SEQ_START_ADDR`（0x0008） | +0x020 | 0x4520 | 設定済み |
| 11, 12 | `RSCC_PDC_MATCH_VALUE_LO` / `HI`（0x0009 / 0x000A） | +0x024 / +0x028 | 0x4510 / 0x4514 | 設定済み |
| 13〜17 | `RSCC_SEQ_MEM_0_DRV0` +0〜+4（0x0180〜） | +0x600〜+0x610 | 0xEAAAE5A0、0xE1A1EBAB、0xA2E0A581、0xECAC82E2、0x0020EDAD | すべて 0 |

  - そのあと PDC（0xB290000）に `PDC_GPU_SEQ_START_ADDR=0` と `PDC_GPU_ENABLE_PDC=0x80000001` を書く（799〜800 行）。a660 ファミリーは `pdc_in_aop=true` なので、PDC の TCS とシーケンスは書かない。**PDC は読むだけで電話がリセットされるので触らない**（§9.4）。今の状態は確かめられない [U]。
  - ※ HIDDEN_TCS の 3 つの ADDR のうち 2 つに、v27 の時点で 0x82204514 と 0x82204510 が入っていた。Linux はここを 0 にするが、ブートローダか AOP が入れた値の可能性がある [U]。まずは設定済みの値（2、10〜12、ADDR）を上書きしない形で試す。
- **起動のたびの処理で、今の実装（3312b49）にないもの**：
  - GMU のコアクロックを 200 MHz、hub を 150 MHz に設定（1340〜1342 行）。今は RCG の既定値（XO と見られる [U]）。
  - 起動用のバス帯域の投票（1355 行）。DDR へのアクセスは SMMU 越しに通っているので、急ぎではない。
  - `AO_HOST_INTERRUPT_CLR = ~0`（1358 行）。
  - **`GMU_RPMH_CTRL`（0x1F8E8）\|= 0xF11**（846〜852 行）：RPMH_INTERFACE（bit0）、LLC（bit4）、DDR（bit8）、MX（bit9）、CX（bit10）、GFX（bit11）の投票を有効にする。
- **`rpmh_start` / `rpmh_stop`**（2 回目以降の起動、停止時）：
  - start：`GMU_RSCC_CONTROL_REQ`（0x23B07）に bit1 を書く。`GMU_RSCC_CONTROL_ACK`（0x23B08）の bit1 を待つ（100 µs 間隔で最大 10 ms）。RSCC の `SEQ_BUSY_DRV0`（0x0101、+0x404）が 0 になるのを待つ。REQ を 0 に戻す。
  - stop：REQ に 1 を書く。`RSC_STATUS0_DRV0` の bit16 を待つ。REQ を 0 に戻す。
- **次の進め方（案）**：
  1. RSCC への書き込み試験（CM3 は reset のまま）：表の 1、3、5、7、9、13〜17 を書いて読み戻す。ADDR はすべて保持する（順8も対象外）。書き込みごとにブレッドクラムを進める。RSCC への書き込みがハイパーバイザに止められないかを、独立した 1 回で確かめる。
  2. RSCC の初期化をしたうえで、`RPMH_CTRL=0xF11` を足して `0x80` を実行する。`FW_INIT_RESULT` とログの記録が v35 からどう変わるかを見る。
  3. 変わらなければ、GMU のクロックを 200 MHz にする（GPU_CC の RCG の設定）。
  - GMU 起動のコードはユーザーが書く。

### 9.10.1 RSCC 単独書き込み試験の実装（実機未実行）

`EpiGpuProbe=0x100`（bit8）で実行する。実装は `src/epinephrine/epi_gpu.cxx` の既存 CX 窓に組み込んだ。フラグはハードウェアアクセス前に 0 に戻して flush し、解除に失敗した場合は試験しない。bit0/1 以外の別試験との併用は拒否するため、`0x80` の CM3 起動は同時に走らない。ファームウェアも不要。

- CX が開始時点で collapse していることを要求し、CX と5ブランチを有効にする。CM3_SYSRESET=1、GX GDSC collapse と GMU 側の GX OFF、5ブランチの CLK_OFF=0、RSCC_CONTROL_REQ/ACK=0、RSCC SEQ_BUSY=0 を確認する。前提不成立なら RSCC には書かない。
- 対象は dword 順に `0x004, 0x00E, 0x010, 0x012, 0x100, 0x180..0x184` の10項目。設定値は上表のとおり。すべての元値を先に読み、各書き込みを即時読み戻しして完全一致で比較する。失敗した項目を含め、書き込み済みの項目すべてを逆順に復元して読み戻す。復元不一致でも残りの復元を試みる。その後、既存の処理でブランチと CX を元に戻す。
- HIDDEN_TCS の全 ADDR（`0x00D, 0x00F, 0x011`）、PDC_SLAVE_ID、PDC_SEQ_START/MATCH は保持する。GPU PDC のマップ・読み書き、RPMH_CTRL、RSCC_CONTROL_REQ、CM3_SYSRESET への書き込みは行わない。
- ブレッドクラムは `0x900` が前提確認、`0x901` が RSCC idle 確認と元値の保存、`0x910+i` が項目 i の設定、`0x930+i` が項目 i の復元。i は0始まり。設定時はブレッドクラムの保存・flush に失敗したら次の書き込みを中止する。復元は保存に失敗しても実行する。CX の後始末は既存の `0x340..0x346`、正常に戻れば最終ステップは `0xFFFF`。

EpiDiag の診断形式：

| 値 | 内容 |
|---|---|
| `GpuRsccW`（REG_BINARY） | 上記順の10レコード、各5 DWORD（little endian）：`{Dword, Original, Value, Readback, Restored}`。合計200バイト。Dword は 0x03DE0000 からの dword offset（バイト位置は×4）。未読の Readback/Restored は 0xFFFFFFFF、元値保存前の Original は0。試験関数未到達なら空データ |
| `GpuRsccWStatus`（REG_DWORD） | 0 設定・復元の全比較成功、1 RSCC map失敗、2 前提不成立、3 設定読み戻し不一致、4 復元読み戻し不一致、5 ブレッドクラム保存・flush失敗、6 別試験との併用を拒否、7 試験関数未到達。後始末で追加失敗した場合の優先順位は4、5、3 |
| `GpuRsccWCount`（REG_DWORD） | 書き込みを試みた項目数（0〜10）。不一致の項目も含む |
| `GpuRsccWBadIndex`（REG_DWORD） | 設定の不一致、または設定直前のブレッドクラム失敗の項目番号。該当なしは0xFFFFFFFF |
| `GpuRsccWRestoreBadIndex`（REG_DWORD） | 最初の復元不一致の項目番号（復元は逆順）。該当なしは0xFFFFFFFF |
| `GpuCxStatus` | 既存値に加え17が RSCC 試験失敗。14は開始時に CX が collapse していない。CX の復元結果も併読する |
| `GpuProbeStatus` | 既存値に加え6が別試験との併用、7がワンショット解除の保存・flush失敗 |

`GpuCxText` にも `rscc_w_status`、`rscc_w_count`、`rscc_w_bad` を追記する。`GpuRsccWStatus=0` でも CX の後始末は別なので `GpuCxStatus` を必ず併読する。今回の変更ではビルド・署名・配置・実機実行は行っていない。

**結果（2026-11-08、v34-akat、Epinephrine v36 / 20.0.2.36、`EpiGpuProbe=0x100`）：成功** [P]。`GpuRsccWStatus=0`、`GpuRsccWCount=10`、`GpuRsccWBadIndex` と `GpuRsccWRestoreBadIndex` はどちらも 0xFFFFFFFF、`GpuCxStatus=0`。

- 10 項目とも、書く前の値は 0（v27 と同じ）。書いた値はそのまま読み戻せ、すべて 0 に戻った。
- ハイパーバイザは RSCC（0x3DE0000）への書き込みを止めない。GPU PDC（0xB290000）とは扱いが違う。
- CM3 は最後まで reset のまま（`cm3_sysreset=1`）。CX も正常に落ちた。
- 次は §9.10 の 2 番目：`0x80` の起動に、RSCC の初期化と `GMU_RPMH_CTRL=0xF11` を足す。

### 9.10.2 0x80 起動試験への RSCC / RPMH_CTRL 追加（実機未実行）

`EpiGpuProbe=0x80` の `EpiGmuBootTest` に §9.10 の2番目を追加した。独立試験 `0x100` と同じ10項目・同じ値を使い、HIDDEN_TCS の全 ADDR と PDC slave/sequence/match は保持する。GPU PDC、RSCC_CONTROL_REQ、クロック設定には書かない。

- CM3 reset、GX OFF、CX と5ブランチ ON の既存前提を確認する。RSCC_CONTROL_REQ/ACK と RSCC SEQ_BUSY が0であることも確認し、RSCC の元値をすべて保存してから初期化する。各書き込みを即時読み戻しし、不一致やブレッドクラム失敗なら CM3 を解放せず後始末する。
- 続いて GMU setup と TCM コピー、SMMU Enable、CM3 解放へ進む。GMU setup の末尾（index 18）に `GMU_RPMH_CTRL`（dword `0x1F8E8`）への `0xF11` を追加し、比較マスクは `0xFFFFFFFF`。`GpuGmuSetup` は19レコード×20バイト＝380バイトとなる。
- 起動完了・時間切れ後の `GpuGmuRegs` と `GpuGmuLog`（先頭0x1000バイト）の採取は従来どおり。`GpuGmuRegs` の先頭 DWORD が FW_INIT_RESULT。v35 の `0x800` とログ4件から変化したかを実機で確認する。
- RSCC は CM3 起動中には復元しない。CM3 reset と SMMU Disable の成功後、GMU setup（RPMH_CTRL を含む）を復元し、その後 RSCC を逆順に復元・読み戻しする。CM3 reset、SMMU Disable、GMU 設定復元に失敗した場合は RSCC の設定とマップも保持する。RSCC 復元は途中で失敗しても残りを試み、失敗時は既存の teardown 失敗と同じく CX・マップ・メモリを保持する。

追加診断（EpiDiag）：

| 値 | 内容 |
|---|---|
| `GpuGmuRsccSetup`（REG_BINARY） | 独立試験と同じ順の10レコード×20バイト。`{Dword, Original, Value, Readback, Restored}`。Dword は RSCC 0x03DE0000 からの dword offset。未読の Readback/Restored は0xFFFFFFFF。元値保存前は空データ |
| `GpuGmuRsccBadIndex`（REG_DWORD） | 初期化の書き込み不一致、または書き込み直前のブレッドクラム失敗の0始まりの番号。該当なしは0xFFFFFFFF |
| `GpuGmuRsccRestoreBadIndex`（REG_DWORD） | 復元不一致または復元直前のブレッドクラム失敗の最初の番号。復元は逆順。該当なしは0xFFFFFFFF |
| `GpuGmuRsccRestoreStatus`（REG_DWORD） | 復元の NTSTATUS。0なら成功、未試行なら STATUS_NOT_FOUND。復元不一致は STATUS_IO_DEVICE_ERROR。ブレッドクラム保存に失敗しても復元書き込み自体は試みる |
| `GpuGmuStatus` | 新規9＝RSCC 初期化の書き込み・読み戻し・ブレッドクラム失敗（CM3 未解放）。RSCC idle の前提不成立は既存の1、復元失敗は既存の8。`GpuGmuNtStatus` は後始末開始時の状態を保持する |

ブレッドクラムは `0x680` が RSCC idle 確認・元値保存、`0x690+i` が初期化、`0x6B0+i` が復元（i は0始まり）。GMU_RPMH_CTRL は setup index 18 なので設定時 `0x612`、復元時 `0x652`。今回の変更ではテスト・ビルド・署名・配置・実機実行は行っていない。

**結果（2026-11-08、v34-akat、Epinephrine v37 / 20.0.2.37、`EpiGpuProbe=0x80`）：GMU の起動に成功** [P]。

| 項目 | v35（RSCC なし） | v37 |
|---|---|---|
| `GpuGmuStatus` | 7（時間切れ） | **0** |
| `FW_INIT_RESULT` | 0x800 | **0x100** |
| `GMU2HOST_INTR_INFO` | 0x4 | 0 |
| SMMU `FSR` | 0x400（fault なし） | 0x400（fault なし） |
| ログの記録 | 4 件 | 6 件 |
| `GpuCxStatus` | 16 | 0 |

- RSCC の 10 項目は書いた値のまま読め、終了後にすべて 0 へ戻った（`GpuGmuRsccRestoreStatus=0`）。`GMU_RPMH_CTRL` も 0xF11 のまま読めた。
- Disable、CM3 の reset、CX を落とす処理はすべて成功（`KeepCx=0`、`cm3_sysreset=1`、`rpmh_power_state=0xF`）。
- ログ：(0x21, 番号 1, 0)、0x23 が 4 件（番号 1、2、3、0x3A、値はどれも 0xDEADBA55）、(0x21, 番号 5, **0x100**)。最後の 0x21 は初期化の結果と見られる [U]。v35 では最後が (0x21, 番号 3, 0x1264) だった。どちらも約 6 ms の間に書かれている。
- わかったこと：PDC に触れなくても、RSCC の初期化と `RPMH_CTRL` だけで GMU のファームウェアの初期化は通る。a660 ファミリーで PDC を AOP が持つという見立て（§9.2）と合う [I]。
- 次は HFI（§9.11）。

### 9.11 HFI の手順（本家 Linux、A635 = 7c3、非 legacy）

事実の出典は本家 Linux の `a6xx_hfi.c`、`a6xx_hfi.h`、`a6xx_gmu.c`、`a6xx_gmu.xml`、`a6xx_catalog.c`、`kodiak.dtsi`。行番号は手元の参照コピーのもの。コードは持ち込まない。

**A635 の扱い** [P]：chip id 0x06030500 は `adreno_is_7c3`。カタログ（`a6xx_catalog.c` 1124 行）には `bcms`、`clx_tbl`、`thinmem_config`、`gmu_chipid`、IFPC の quirk がない。kodiak.dtsi の GPU の OPP には `qcom,opp-acd-level` がない。したがって ACD、CLX、IFPC、THINMEM のメッセージは送られない。`gbif_cx = a640_gbif`（GBIF_QSB_SIDE0〜3 = 0x00071620）は `fw_start` で書かれるが、今の実装にはない。

**1. キュー表**（`a6xx_hfi_init`、1155〜1198 行）：今の `GmuQueues()`（3312b49）と同じ。表のヘッダは 6 dword（size は 168 バイト）。キューのヘッダは 12 dword が 3 つで、HFI 領域の +0x1000（コマンド、id 0）、+0x2000（応答、id 1）、+0x3000（デバッグ、id 2）に置く。各キューは 0x400 dword。

**2. HFI の開始**（`a6xx_gmu_hfi_start`、346 行。`gmu_start` の成功直後に呼ばれる）：
- `GMU_HFI_CTRL_INIT`（0x1F986）= 1。
- `GMU_HFI_CTRL_STATUS`（0x1F980）の bit0 を待つ（100 µs 間隔、最大 10 ms）。

**3. 送信**（`a6xx_hfi_send_msg` 212 行、`a6xx_hfi_queue_write` 72 行）：
- 先頭 dword は `(seqnum << 20) | (0 << 16) | (dwords << 8) | id`。seqnum は 1 から始まり、`% 0xFFF`。
- コマンドキューの `write_index` から書き、`size`（0x400）で折り返す。書いたあと、4 dword 境界まで 0xFAFAFAFA で埋める。空き（CIRC_SPACE）が足りなければ送らない。
- バリアのあと `write_index` を更新し、`GMU_HOST2GMU_INTR_SET`（0x1F994）= 1。

**4. 応答の待ち方**（`a6xx_hfi_wait_for_ack` 149 行）：
- `GMU_GMU2HOST_INTR_INFO`（0x1F992）の bit0（MSGQ）を待つ（100 µs 間隔、最大 1 s）。マスク（0x1F993）が全部立っていても INFO は読める。
- `GMU_GMU2HOST_INTR_CLR`（0x1F991）= 1。
- 応答キューを読む。`read_index == write_index` なら空なので、`rx_request = 1` にしてもう一度待つ。先頭 dword の bit15:8 が dword 数。読んだあと `read_index` を 4 dword 境界に揃えて更新する。
- 応答の形：`{header, ret_header（送った header の写し、seqnum は bit31:20）, error, payload[16]}`。id 126 は ACK の定義値だが、応答判定では必須にしない。id 100 は FW のエラー通知 `{header, code, payload[2]}` として先に処理し、それ以外は3 DWORD以上かつ ret_header の seqnum が一致すれば応答候補とする。成功には ret_header 全体の一致と error=0 を要求する。条件外のパケットは記録して読み飛ばす。

**5. メッセージの順番**（`a6xx_hfi_start` 1060 行。A635 で実際に送られるもの）：

| 順 | メッセージ | id | 大きさ | 中身 |
|---|---|---|---|---|
| 1 | PERF_TABLE | 4 | 59 dword | 下の 6 |
| 2 | BW_TABLE | 3 | 160 dword | 下の 7 |
| 3 | CORE_FW_START | 14 | 2 dword | handle = 0 |
| 4 | START | 10 | 1 dword | なし |

そのあと Linux は `GMU2HOST_INTR_CLR = ~0`、`GMU2HOST_INTR_MASK = ~CM3_FAULT`（bit23 だけ有効）にして、`a6xx_gmu_set_initial_freq` で `GX_BW_PERF_VOTE`（id 30）を送る。**これは GX の電源を入れる要求なので、最初の試験には入れない。**

**6. PERF_TABLE**（`a6xx_hfi_send_perf_table` 329 行、投票の作り方は `a6xx_gmu.c` 1772〜1917 行）：
- 形：`{header, num_gpu_levels, num_gmu_levels, gx_votes[16] = {vote, acd, freq}, cx_votes[4] = {vote, freq}}`。freq は kHz。acd はすべて 0xFFFFFFFF。0 番は「off」（freq 0、vote 0）。
- vote = `(primary のレベル値 << 16) | (secondary の番号 << 8) | primary の番号`。primary は OPP のレベル以上で最初の cmd-db のレベル、secondary はその primary の値以上で最初のレベル（なければ最大）。
- GX：primary は gfx.lvl、secondary は mx.lvl（gmxc.lvl がないため）。CX：primary は cx.lvl、secondary は mx.lvl。cmd-db の値は §9.4 の実測。
- kodiak.dtsi の OPP と、計算した vote：

| 対象 | 周波数 | OPP レベル | vote | opp-supported-hw |
|---|---|---|---|---|
| GX 0 | 0 | — | 0x00000000 | — |
| GX | 315 MHz | LOW_SVS（64） | 0x00400201 | 0x17 |
| GX | 450 MHz | SVS（128） | 0x00800302 | 0x17 |
| GX | 550 MHz | SVS_L1（192） | 0x00C00403 | 0x01 / 0x16 |
| GX | 608 MHz | SVS_L2（224） | 0x00E00504 | 0x16 |
| GX | 700 MHz | NOM（256） | 0x01000605 | 0x06 |
| GX | 812 MHz | NOM_L1（320） | 0x01400706 | 0x06 |
| GX | 840 MHz | TURBO（384） | 0x01800807 | 0x02 |
| GX | 900 MHz | TURBO_L1（416） | 0x01A00908 | 要確認 |
| CX 0 | 0 | — | 0x00000000 | — |
| CX | 200 MHz | MIN_SVS（48） | 0x00400202 | — |

- この電話の speedbin（ヒューズ）はまだ読んでいない [U]。315 MHz と 450 MHz は supported-hw が 0x17 で、カタログの speedbin（0、1、2、4 番）のどれでも有効なので、最初の試験は GX を 3 段（0、315、450）、CX を 2 段（0、200）にするのが安全 [I]。

**7. BW_TABLE**（`adreno_7c3_build_bw_table` 649 行。bcms がないので固定値）：
- 形：`{header, bw_level_num, cnoc_cmds_num, ddr_cmds_num, cnoc_wait_bitmask, ddr_wait_bitmask, cnoc_cmds_addrs[6], cnoc_cmds_data[2][6], ddr_cmds_addrs[8], ddr_cmds_data[16][8]}`。
- 値：`bw_level_num = 1`、`ddr_cmds_num = 3`、`ddr_wait_bitmask = 0x07`、ddr のアドレスは 0x50004、0x50000、0x50088、ddr_cmds_data[0][0..2] はすべて 0x40000000。`cnoc_cmds_num = 1`、`cnoc_wait_bitmask = 0x01`、cnoc のアドレスは 0x5006C、cnoc_cmds_data[0][0] = 0x40000000（off）、[1][0] = 0x60000001（on）。
- アドレスは cmd-db の BCM のアドレス。この電話の cmd-db と照合できる [U]。

**8. 進め方（案）**：
1. HFI の開始と PERF_TABLE、BW_TABLE だけを送る。応答（error、ret_header）と 3 つのキューの read/write index を記録する。そのあと今までどおり CM3 を reset に戻す。
2. 通ったら CORE_FW_START と START を足す。
3. GX の投票（`GX_BW_PERF_VOTE`）は、GX 側の準備（GX GDSC など）を調べてから。
- 注意 [U]：BW_TABLE には CNOC の「on」投票（0x60000001）が入っている。GMU が動いている間に RPMh へ投票し、CM3 の reset だけでは取り消されないかもしれない。Linux は止める前に `PREPARE_SLUMBER`（id 33）と OOB の手順を踏む。試験のあとは `rpmh_power_state` などを読んで確かめる。
- GMU を扱うコードはユーザーが書く。

### 9.11.1 HFI 開始・PERF_TABLE・BW_TABLE の実装（実機未実行）

`EpiGpuProbe=0x80` を拡張した。FW_INIT_RESULT の完了確認後に HFI を開始し、PERF_TABLE（id 4、seq 1、59 DWORD）と BW_TABLE（id 3、seq 2、160 DWORD）を1件ずつ送って ACK を待つ。`0x80` 単独ではここまで。CORE_FW_START と START は追加の bit9 を指定した `0x280` で送る（§9.11.2）。GBIF QSB と GX_BW_PERF_VOTE はさらに bit10 を指定した `0x680` のみ（§9.12.1）。PREPARE_SLUMBER は追加していない。キュー ABI の照合元は [本家 a6xx_hfi.h](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/adreno/a6xx_hfi.h) と [a6xx_hfi.c](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/adreno/a6xx_hfi.c)（事実のみ、コードの取り込みなし）。

- PERF_TABLE は GX が off / 315000 / 450000 kHz の3段、CX が off / 200000 kHz の2段。投票値は上記の実測 cmd-db に基づく固定値。BW_TABLE は上記7c3固定値を使う。両メッセージとも未使用の投票・アドレス・データは0、GX の ACD は0xFFFFFFFF。
- HFI_CTRL_INIT=1 の後、HFI_CTRL_STATUS bit0 を100 µs間隔で最大10 ms待つ。共有 RAM は volatile とメモリバリアで読み書きし、4 DWORDへのパディングを含む空きを確認してからコマンドを公開する。キュー位置・サイズ・index・メッセージ長を検証し、破損時は読み進めない。
- 各応答の待ち時間は100 µs間隔で最大1 s。MSGQ 割り込みをクリアし、応答を読む。id 100 以外で3 DWORD以上、packet[1] の seqnum が一致すれば応答とみなし、ret_header 全体が送信 header と一致し、error=0なら成功。id 126 の条件は設けない。読み飛ばしたパケットは件数・最後の長さ・先頭8 DWORDを記録する。FWエラー通知（id 100）は別途件数と最後の4 DWORDも記録して読み続ける。異常や時間切れでも既存のレジスタ・SMMU fault・ログの採取を行ってから CM3 を reset に戻す。
- BW_TABLE の write_index 公開後は、doorbell や応答待ちが失敗した場合も投票済みの可能性があると扱う。CM3 reset 後に最大10 ms待ち、CM3 reset の維持、RSCC SEQ_BUSY=0、RSCC_CONTROL_REQ/ACK=0、GX GDSC collapse / PWR_ON=0、GX HM OFF を確認する。rpmh_power_state は診断として記録し、0xFとの一致を条件にしない。上記条件を確認できなければ status 8 / KeepCx=1 とし、SMMU・RSCC・GMU設定・マップ・バッファ・CXを保持する。RSCC が停止していても CNOC投票が取り消された証明にはならない [U]。PREPARE_SLUMBER/OOB での停止は今回の対象外。

EpiDiag の追加診断（REG_BINARY は little endian）：

| 値 | 内容 |
|---|---|
| `GpuGmuHfiStatus`（REG_DWORD） | HFI 開始と指定された全メッセージの交換の NTSTATUS。0は全 ACK 成功、STATUS_NOT_FOUNDは未到達。`GpuGmuStatus=10` は HFI 試験失敗。teardown 失敗で status 8 になってもこの値は保持する |
| `GpuGmuHfiCtrlStatus`（REG_DWORD） | 開始待ちで最後に読んだ HFI_CTRL_STATUS。未読は0xFFFFFFFF |
| `GpuGmuHfiBwPublished`（REG_DWORD） | BW_TABLE の write_index を公開したら1 |
| `GpuGmuHfiIdleStatus`（REG_DWORD） | BW公開後、reset後の停止状態確認の NTSTATUS。0は上記条件を観測、STATUS_IO_TIMEOUTは未確認、STATUS_NOT_FOUNDは未試行 |
| `GpuGmuHfiMessages`（REG_BINARY） | PERF、BW、CORE_FW_START、START、GX_BW_PERF_VOTE、PREPARE_SLUMBERの順で各148バイト、合計888バイト。各37 DWORD：`{SentHeader, NtStatus, AckDwords, Ack[19], Skipped, FwErrors, LastFwError[4], LastSkippedDwords, LastSkipped[8]}`。応答は `{header, ret_header, error, payload[最大16]}`。Skipped はFWエラー通知も含む読み飛ばし件数。LastSkippedDwords は最後に読み飛ばしたパケットの全長（DWORD数）、LastSkipped は先頭最大8 DWORD（短い場合の残りは0）。未送信の NtStatus は STATUS_NOT_FOUND。AckDwords=0は未取得。サイズ不正時は申告された長さと先頭headerを残す場合があるため、NtStatus・AckDwordsを併読する |
| `GpuGmuHfiQueues`（REG_BINARY） | 9レコード×28バイト＝252バイト。各 `{Stage, CmdRead, CmdWrite, RspRead, RspWrite, DebugRead, DebugWrite}`。Stage 0=開始前、1=HFI ready、2=PERF交換終了、3=BW交換終了、4=CORE_FW_START交換終了、5=START交換終了、6=VOTE交換終了、7=slumber/BUSY/キュー確認後、8=CM3 reset直後。デバッグキューは消費しない |
| `GpuGmuHfiPower`（REG_BINARY） | 4レコード×24バイト＝96バイト。各 `{Stage, RpmhPowerState, GxGdscr, GxHm, HfiCtrlStatus, Gmu2HostIntrInfo}`。Stage 0=開始前、1=HFI試験終了、2=CM3 reset後（BW公開時は停止待ちの後）、3=GMU/RSCC設定復元後 |
| `GpuGmuHfiRscc`（REG_BINARY） | 4レコード×20バイト＝80バイト。各 `{Stage, Status0, SeqBusy, ControlReq, ControlAck}`。Stage は Power と同じ。Status0 は RSCC dword 0x004、SeqBusy は0x101、ControlReq/ControlAck は GMU 側0x23B07/0x23B08。未取得フィールドは0xFFFFFFFF |

キュー・電源の未取得フィールドは0xFFFFFFFF。FW起動に失敗して HFI 未到達なら HFI バイナリ診断は空。`GpuGmuStatus=0` は FW起動・指定された全メッセージの ACK・後始末の成功を意味する。`GpuGmuHfiStatus=0` だけでは後始末の成功を意味しないため、`GpuGmuStatus`、`GpuGmuKeepCx`、`GpuCxStatus` を併読する。`GpuCxText` には `gmu_hfi_status` も追記する。

ブレッドクラム：`0x700`=開始前のMSGQクリア、`0x701`=HFI_CTRL_INIT、`0x702`=ready待ち、`0x710/720`=PERF/BWキュー書き込み、`0x711/721`=doorbell、`0x712/722`=ACK待ち、`0x713/723`=応答割り込みクリア、`0x730`=reset後の停止確認。書き込み・doorbell・割り込みクリアの前に保存とflushを確認する。テスト用 shim には最小限のHFI応答を追加したが、今回テスト・ビルド・署名・配置・実機実行は行っていない。

**結果 1（2026-11-08、v34-akat、Epinephrine v38 / 20.0.2.38、`EpiGpuProbe=0x80`）：PERF_TABLE の ACK を読み飛ばして時間切れ** [P]。

- `HFI_CTRL_STATUS=1`。PERF_TABLE（header 0x00103B04）はファームウェアが読み（コマンドキュー r/w = 0x3C/0x3C）、4 dword の応答を書いた（応答キュー w=4）。
- 実装が応答の id に 126 を要求していたため、読み飛ばした（skipped=1）。1 秒で時間切れになり `GpuGmuStatus=10`。BW_TABLE は送っていない。
- GMU のログに応答の header 0x00010304 が残っていた：id は **元のコマンドの id（4）**、大きさ 3、種類（bit19:16）1。本家 Linux の `a6xx_hfi_wait_for_ack` は id を見ず、id 100 かどうかと ret_header の seqnum だけを見る。
- `GMU_RPMH_POWER_STATE`（0x1F8EC）は、ファームウェアが動き出すと 0 になり、CM3 を reset に戻したあとも 0 のまま。CX 窓を開いた直後は 0xF。slumber の手順を踏まないかぎり 0xF には戻らないと見られる [U]。そこでアイドル確認は、CM3 の reset、RSCC の `SEQ_BUSY`／`REQ`／`ACK` が 0、GX OFF で判断するように変えた。

**結果 2（v39 / 20.0.2.39、ACK の判定を Linux と同じにした版）：PERF_TABLE と BW_TABLE の両方に ACK（error 0）** [P]。

| 項目 | 値 |
|---|---|
| `GpuGmuStatus` / `GpuGmuHfiStatus` / `GpuGmuHfiIdleStatus` | 0 / 0 / 0 |
| `GpuGmuKeepCx` / `GpuCxStatus` | 0 / 0 |
| PERF_TABLE（送信 0x00103B04） | ACK {0x00010304, 0x00103B04, 0} |
| BW_TABLE（送信 0x0020A003） | ACK {0x00110303, 0x0020A003, 0} |
| コマンドキュー r/w | 0xDC / 0xDC（60 + 160 dword） |
| 応答キュー r/w | 0x8 / 0x8 |
| デバッグキュー r/w | 0 / 0 |
| RSCC `SEQ_BUSY` / `REQ` / `ACK` | 最初から最後まで 0 |
| GX GDSC | OFF のまま |
| SMMU `FSR` | 0x400（fault なし） |

- ファームウェアの ACK の header は `(ファームウェア側の seq << 20) | (1 << 16) | (3 << 8) | 元のコマンドの id`。seq は 0 から数える。2 dword 目は送った header の写し、3 dword 目は error。
- BW_TABLE を受け取っても、RSCC のシーケンサは動かなかった。
- 次は CORE_FW_START（id 14）と START（id 10）。GX の投票はまだ入れない。

### 9.11.2 CORE_FW_START / START の追加試験

`EpiGpuProbe` の bit9（0x200）を追加した。`0x280 = 0x80 | 0x200` のときだけ、BW_TABLE の応答成功後に CORE_FW_START、START を順に送る。`0x80` は PERF/BW までの従来動作を維持する。bit9 単独は `GpuProbeStatus=6` としてハードウェアアクセス前に拒否する。bit9 使用時はワンショット解除・flush の成功を確認してから進み、保存に失敗した場合は `GpuProbeStatus=7` で止める。

| メッセージ | id | seq | DWORD数 | 内容 | 送信header | ブレッドクラム |
|---|---|---|---|---|---|---|
| CORE_FW_START | 14 | 3 | 2 | header、handle=0 | 0x0030020E | 0x740=キュー書き込み、0x741=doorbell、0x742=応答待ち、0x743=割り込みクリア |
| START | 10 | 4 | 1 | headerのみ | 0x0040010A | 0x750=キュー書き込み、0x751=doorbell、0x752=応答待ち、0x753=割り込みクリア |

どちらも既存の `GmuHfiExchange()` を使い、4 DWORD境界まで0xFAFAFAFAで埋める。失敗した場合は後続を送らず、状態・ログを採取して既存の後始末へ進む。FW側の応答headerは予測値を条件にせず、従来どおり ret_header の一致と error=0で成功を判定する。

HFI 到達時の診断サイズは、現在は全モードとも Messages が888バイト、Queues が252バイト（§9.13.1 のSLUMBER追加で拡張）。指定されないメッセージは NtStatus=STATUS_NOT_FOUND、対応する Queue stage は未取得（0xFFFFFFFF）。CM3 reset 後のキューは stage 8に記録する。Power / Rscc の形式は維持し、stage 1は指定された試験全体の終了後（0x1E80はslumber後）、stage 2はreset・停止確認後となる。v40 の実測時点では592バイト・196バイトで、reset は stage 6だった。

実機ではコマンドキュー index が 0xDC→0xE0→0xE4 と進むか、応答・デバッグキューに自発メッセージが増えるか、GX GDSC と RPMH_POWER_STATE、GMUログの変化を確認する。START が GX の電源状態を変えるかは未確認 [U]。GX_BW_PERF_VOTE は送らず、後始末は従来どおり CM3 reset、RSCC/GXの停止確認、SMMU Disable、GMU/RSCC復元を使う。条件不成立なら status 8 / KeepCx=1となる。今回テスト・ビルド・署名・配置・実機実行は行っていない。

**結果（2026-11-08、v34-akat、Epinephrine v40 / 20.0.2.40、`EpiGpuProbe=0x280`）：4 つのメッセージすべてに ACK（error 0）** [P]。

| 項目 | 値 |
|---|---|
| `GpuGmuStatus` / `GpuGmuHfiStatus` / `GpuGmuHfiIdleStatus` | 0 / 0 / 0 |
| `GpuGmuKeepCx` / `GpuCxStatus` / `GpuProbeStatus` | 0 / 0 / 0 |
| CORE_FW_START（送信 0x0030020E） | ACK {0x0021030E, 0x0030020E, 0} |
| START（送信 0x0040010A） | ACK {0x0031030A, 0x0040010A, 0} |
| コマンドキュー r/w | 0xDC → 0xE0 → 0xE4（どちらも 4 dword ずつ） |
| 応答キュー r/w | 0x8 → 0xC → 0x10（ACK の分だけ） |
| デバッグキュー r/w | 0 / 0 のまま |
| GX GDSCR / GX HM | 0x00222001 / 0xC0（OFF のまま、全 stage） |
| `RPMH_POWER_STATE` | 0（stage 0〜3） |
| RSCC `SEQ_BUSY` / `REQ` / `ACK` | 最初から最後まで 0 |
| SMMU `FSR` | 0x400（fault なし） |

- ACK の header は予想どおり `(ファームウェア側の seq << 20) | (1 << 16) | (3 << 8) | id`。自発的なメッセージは届かず、読み飛ばしも 0 件。
- GMU のログ（19.2 MHz とすると）：
  - CORE_FW_START を受けたあと（0x21, 2, 0x0030020E）、0x23 の記録が 5 件（番号 4、5、6、0x12、7、値はどれも 0xDEADBA55）と、新しい ID 0x30 の記録（番号 0、値 0x7476A2A1）が 1 件。そのあと ACK（0x21, 3, 0x0021030E）。受信から ACK まで約 0.7 ms。0x23 の続き番号は起動時の 1〜3、0x3A に続くもので、CORE_FW_START で残りの初期化が進んだと見られる [U]。0x30 の値の意味は不明 [U]。
  - START を受けたあと（0x21, 2, 0x0040010A）、ID 0x1E の記録（番号 0、値 0）が 1 件。そのあと ACK（0x21, 3, 0x0031030A）。
- START を受けても、ファームウェアは GX の電源を入れにいかず、RSCC のシーケンサも動かなかった。後片付けはすべて成功した。
- 次の候補：GX の投票（`GX_BW_PERF_VOTE`、id 30）。その前に、GX GDSC を入れるための準備（GBIF QSB の設定、GMU のクロック、止めるときの `PREPARE_SLUMBER`／OOB）を調べる。

### 9.12 GX を入れる前に必要なこと（本家 Linux、A635 = 7c3、非 legacy）

事実の出典は本家 Linux の `a6xx_gmu.c`、`a6xx_gpu.c`、`a6xx_hfi.c/.h`、`a6xx_gmu.xml`、`a6xx.xml`、`a6xx_catalog.c`、`gpucc-sc7280.c`、`gcc-sc7280.c`、`kodiak.dtsi`。行番号は手元の参照コピーのもの。コードは持ち込まない。

**1. GX の電源を入れるのは OOB の GPU_SET であり、GX_BW_PERF_VOTE ではない** [P]
- `a6xx_gmu_resume`（1322 行）は、HFI の開始のあと `set_initial_freq` で `GX_BW_PERF_VOTE` を送る。この時点では GX はまだ入っていない。
- GX が入るのは `hw_init`（a6xx_gpu.c 1179 行）の最初の `a6xx_gmu_set_oob(GMU_OOB_GPU_SET)`。「GPU の設定が終わるまで GMU に GPU を入れたままにさせる」という意味。最後に `clear_oob(GPU_SET)`（1533 行）で、GMU に電源管理を返す。
- `gxpd`（GX GDSC の genpd）は復旧のときにしか使わない（1282 行のコメント）。ふだん GX GDSC を操作するのは GMU のファームウェア。
- 非 legacy の OOB の GPU_SET（364〜468 行）：
  - `HOST2GMU_INTR_SET`（0x1F994）に bit30 を書く。
  - `GMU2HOST_INTR_INFO`（0x1F992）の bit31 を待つ（100 µs 間隔、最大 10 ms）。
  - `GMU2HOST_INTR_CLR`（0x1F991）に bit31 を書く。
  - 解除は `HOST2GMU_INTR_SET` に bit31。
  - 7c3 は非 legacy なので、BOOT_SLUMBER と DCVS の OOB（`set_new` がない）は使えない。

**2. GX_BW_PERF_VOTE（id 30）**（a6xx_hfi.c 1003 行）
- 形は 4 dword：`{header, ack_type = 1（応答を待つ）, freq = PERF_TABLE の GX の番号, bw = 0}`。
- 7c3 にはカタログの `bcms` がないので、bw はいつも 0。そのため Linux は、CPU 側でも `dev_pm_opp_set_opp` を呼ぶ（228〜237 行、1209 行）。これは interconnect `gfx-mem`（MASTER_GFX3D → EBI1）への帯域の投票で、315 MHz の OPP の値は peak 1804000 kBps。Windows で同じことをする方法はまだない [U]。今は、ほかのマスターが DDR を起こしているので通っていると見られる [I]。
- PERF_TABLE の GX の番号は 1 = 315 MHz、2 = 450 MHz（§9.11 の 6）。

**3. 7c3 のアイドル状態は ACTIVE（0）** [P]
- `idle_level` は、IFPC の quirk がなければ `GMU_IDLE_STATE_ACTIVE`（0）になる（2349 行）。7c3 には IFPC の quirk がない。
- `a6xx_gmu_wait_for_idle` は `RPMH_POWER_STATE == idle_level` を待つ。v38〜v40 で見えた `RPMH_POWER_STATE=0` は、この ACTIVE と同じ値で、異常ではない。
- `a6xx_gmu_power_config` は、IFPC／SPTP の設定をせずに `PWR_COL_INTER_FRAME_CTRL=0x9C40400` と `RPMH_CTRL` だけを書く。`SYS_BUS_CONFIG`／`ICACHE_CONFIG`／`DCACHE_CONFIG`（0x1F40F／0x1F400／0x1F401）にはどれも 1 を書く。

**4. 止め方（`a6xx_gmu_shutdown`、1427 行）** [P]
1. **GPU の初期化（`hw_init`）をしないまま止める場合は、先に OOB の GPU_SET と解除を 1 回行う。** Linux のコメントは「最後に起動してから OOB の GPU_SET をしないまま PREPARE_SLUMBER を送ると、ファームウェアの電源の状態が狂う」と言っている。今の試験はまさにこの状態にある。
2. `wait_for_idle`（`RPMH_POWER_STATE == 0`）。
3. `bus_halt`：GBIF を止める（GX 側のレジスタ）。
4. `notify_slumber`（577 行）：
   - `POWER_COUNTER_ENABLE`（0x1F840）= 0。
   - `PREPARE_SLUMBER`（id 33、3 dword `{header, bw = 0, freq = 0}`）を送る。
   - `AO_AHB_FENCE_CTRL`（0x23B10）= 0。
   - 7c3 では `CX_FALNEXT_INTF`（0x1F8F1）= 1（GEMNoC の対策。これがないと CX GDSC が落ちないことがある）。
5. `AO_GPU_CX_BUSY_STATUS`（0x23B0C）の bit23（GPUBUSYIGNAHB）が 0 になるのを待つ（100 µs 間隔、最大 10 ms）。
6. HFI を止める。割り込みのマスク（0x23B06、0x1F993）を全部立てる。`CM3_SYSRESET=1`。`rpmh_stop`。
- うまくいかないときは `force_off`（1139 行）に進む。`PWR_COL_KEEPALIVE=0`、SPTP を落とす、`rpmh_off`、`AHB_FENCE_STATUS_CLR=7`、`AO_AHB_FENCE_CTRL=0`、CM3 の reset、GPU のソフトリセット、`rpmh_stop` の順。
- `rpmh_off`（1099 行）：RSCC の `TCS0`〜`TCS3_DRV0_STATUS`（RSCC の dword 0x346、0x3EE、0x496、0x53E）の bit0（idle）を待つ。これは「RPMh への投票が残っていない」ことの確認なので、今のアイドル確認にそのまま足せる（読むだけ）。

**5. GBIF の QSB**（`a6xx_gmu_fw_start`、1044〜1046 行）[P]
- 7c3 のカタログは `gbif_cx = a640_gbif`。`GBIF_QSB_SIDE0`〜`SIDE3`（GPU の dword 0x3C03〜0x3C06、バイトで +0xF00C〜+0xF018）に、どれも 0x00071620 を書く。
- 書くのは `a6xx_gmu_start`（CM3 の解放）の直前。「CX の GBIF」なので、GX が OFF でも書けると見られる [I]。
- `GBIF_HALT`（0x3C45）と `RBBM_GBIF_HALT`（0x0016）を 0 に戻すのは、`hw_init` の中（OOB の GPU_SET のあと）。

**6. GMU のクロック**（`a6xx_gmu_resume` 1340 行、`gpucc-sc7280.c` 110〜143 行）[P]
- GMU は 200 MHz：`gpu_cc_gmu_clk_src`（GPU_CC +0x1120、parent map 0）。GCC の GPLL0 の DIV 出力（源の番号 6）を 1.5 で割る。RCG の CFG の値は `(6 << 8) | 2` = 0x602 [I]。
- hub は 150 MHz：`gpu_cc_hub_clk_src`（GPU_CC +0x117C、parent map 1）。同じ源を 2 で割る。CFG は `(6 << 8) | 3` = 0x603 [I]。
- RCG は、CFG を書いたあと CMD の bit0（UPDATE）を立て、0 に戻るのを待つ（RCG2 の一般の手順）[I]。
- 源の `gcc_gpu_gpll0_div_clk_src` は、GCC の投票レジスタ 0x52000 の bit16（`gcc_gpu_gpll0_clk_src` は bit15）。このレジスタはほかのクロックの投票と共有なので、書く前に今の値を読む。Windows の GCC ドライバとぶつからないかは不明 [U]。
- 今の実測（v40）：`gmu_rcg_cmd=0x80000000`（bit31 ROOT_OFF）、`gmu_rcg_cfg=0`（XO、19.2 MHz）、hub も CMD／CFG ともに 0。今は XO のまま、ファームウェアの起動と HFI が通っている。

**7. 進め方（案）**
1. **読むだけ**：次の実行で GCC の 0x52000、RSCC の TCS0〜3 の STATUS、`AO_GPU_CX_BUSY_STATUS`（0x23B0C）を記録する。
2. **GX は OFF のまま**：GBIF QSB の 4 つの書き込みと、`GX_BW_PERF_VOTE`（freq = 1、315 MHz）を足す。Linux も GX が OFF の状態で送っている。GX GDSC と RSCC の TCS が動くかを見る。
3. **GMU のクロックを 200／150 MHz にする**：1 の結果で GCC の bit16 がもう立っているかを確かめてから。
4. **GX を入れる**（OOB の GPU_SET）：止めるのは 4 の手順（OOB の解除 → idle → PREPARE_SLUMBER → BUSY 待ち → CM3 reset）。CM3 の reset だけで済ませると GX が入ったまま残るおそれがある [U]。今の「GX が OFF でなければ KeepCx=1」の安全策は残す。GBIF の halt（`bus_halt`）は GX 側のレジスタを触るので、手順を別に調べる。
- GMU を扱うコードはユーザーが書く。

### 9.12.1 GBIF QSB・GX_BW_PERF_VOTE と状態採取の実装

新しい bit10（0x400）を追加し、`EpiGpuProbe=0x680 = 0x80 | 0x200 | 0x400` で GBIF 設定と GX_BW_PERF_VOTE を実行する。bit10 に bit9 または bit7 が伴わなければ `GpuProbeStatus=6` でハードウェアアクセス前に拒否する。ワンショット解除・flush の成功を確認してから進む。`0x80` / `0x280` の書き込み・送信・後始末の手順は維持し、新規の GCC/GBIF 写像と追加の読み取りも `0x680` だけで行う。

- RSCC 写像は既存の0x2000バイトを維持し、TCS3（+0x14F8）まで含むことをコンパイル時にも確認する。GBIF は物理0x03D0F000の1ページをRWで、GCC vote は0x00152000の1ページを読み取り専用で追加する。GCC、GPUのクロック源、OOB、PDCには書かない。
- GMU setup のログアドレス（PWR_COL_CP_MSG）を設定した直後、残りの bus/cache/IFRAME/RPMH 設定へ進む前に GBIF を設定する。CM3 reset と GX OFF を再確認し、4つの元値をすべて読み、0xFFFFFFFFまたは0xDEADxxxxが1つでもあればGBIFには書かず中止する。正常なら GPU dword 0x3C03〜0x3C06へ各0x00071620を書き、即時読み戻しを完全一致で比較する。失敗時はCM3を解放しない。GMU setup の19レコード・380バイトは変更せず、GBIFには別の診断表を使う。
- START の応答成功後、id=30、seq=5、4 DWORDの `{header, ack_type=1, freq=1, bw=0}` を既存の GmuHfiExchange() で送る。header は0x0050041E、追加のパディングは不要。VOTE直前と交換終了後の状態を記録する。失敗・時間切れは HFI status 10（後始末にも失敗すれば最終 status 8）。応答の判定は従来どおり ret_header の一致と error=0。
- 後始末の GX OFF と KeepCx 判定は維持する。CM3 reset、RSCC/GXの停止確認、SMMU Disable、GMU設定の復元後、書き込み済みGBIFを逆順に復元・読み戻しし、その後RSCCを復元する。GBIF復元は途中で失敗しても残りを試みる。失敗なら既存のteardown失敗と同じくCX・マップ・メモリを保持する。GXがOFFに戻らず既存のidle確認に失敗した場合は、GBIFも復元せず設定を保持する。
- TCSのbit0とAO CX busyのbit23は記録のみとし、今回idle条件には追加しない。TCSがbusyのままなら記録をもとに停止手順の追加を検討する。PREPARE_SLUMBER、OOB GPU_SET、GMUクロック変更は今回の対象外。

追加診断（EpiDiag、REG_BINARYはlittle endian）：

| 値 | 内容 |
|---|---|
| `GpuGmuGbifSetup`（REG_BINARY） | 4レコード×20バイト＝80バイト。各 `{Reg, Original, Value, Readback, Restored}`。RegはGPUベースからのdword（0x3C03〜0x3C06）、Valueは0x00071620。未読の元値・読み戻し・復元値は0xFFFFFFFF。GBIF試験未到達なら空 |
| `GpuGmuGbifStatus` / `GpuGmuGbifRestoreStatus`（REG_DWORD） | 設定・復元のNTSTATUS。未試行はSTATUS_NOT_FOUND。`GpuGmuStatus=11` はGBIFの前提・元値検査・書き込み・読み戻し・ブレッドクラム失敗、復元失敗は8 |
| `GpuGmuGbifBadIndex` / `GpuGmuGbifRestoreBadIndex`（REG_DWORD） | 設定・復元で最初に失敗した0始まりの項目番号、該当なしは0xFFFFFFFF。CM3/GXの前提不成立では項目番号なし |
| `GpuGmuHfiExtra`（REG_BINARY） | 5レコード×48バイト＝240バイト。各 `{Stage, GccVote, Tcs0, Tcs1, Tcs2, Tcs3, CxBusy, CxBusy2, Gbif0, Gbif1, Gbif2, Gbif3}`。Stage 0=HFI開始前（GBIF設定後）、1=HFI終了後（VOTE交換後）、2=reset/停止確認後、3=設定復元後、4=VOTE直前。未取得は0xFFFFFFFF、0x80/0x280またはHFI未到達なら空 |
| `GpuGmuHfiExtraStatus`（REG_DWORD） | 追加読み取り前のブレッドクラム保存・flushの最初の失敗。成功は0、未到達はSTATUS_NOT_FOUND。開始前またはVOTE直前の保存失敗では送信を進めず、後始末中の失敗は復元を妨げない |

ExtraのGccVoteは物理0x00152000（bit15/16を観察）、TCSはRSCC +0xD18/+0xFB8/+0x1258/+0x14F8（bit0を観察）、CxBusy/2はGPU dword 0x23B0C/0x23B0D（bit23を観察）、Gbifはdword 0x3C03〜0x3C06。Power/Rsccの4段階は従来どおりで、VOTE前後のTCSはExtra stage 4と1で比較できる。

HFI診断は全モードで Messages が5件・740バイト、Queues が8段・224バイト。VOTEは Messages[4]、Queue stage 6、reset後はstage 7。指定されないメッセージはSTATUS_NOT_FOUND、キューstageは0xFFFFFFFF。ブレッドクラムは GBIF元値読み取り0x6A0+i、設定0x6C0+i、復元0x6D0+i、VOTEは0x760〜0x763。Extraの各読み取りは `0x770 + Stage*0x10 + i`（i=0がGCC、1〜4がTCS、5/6がCX busy、7〜10がGBIF）で保存・flushを確認する。今回テスト・ビルド・署名・配置・実機実行は行っていない。

**結果（2026-11-08、v34-akat、Epinephrine v41 / 20.0.2.41、`EpiGpuProbe=0x680`）：GBIF の設定と GX_BW_PERF_VOTE の両方が成功** [P]。

| 項目 | 値 |
|---|---|
| `GpuGmuStatus` / `GpuGmuHfiStatus` / `GpuGmuHfiIdleStatus` | 0 / 0 / 0 |
| `GpuGmuKeepCx` / `GpuCxStatus` / `GpuProbeStatus` | 0 / 0 / 0 |
| GBIF QSB SIDE0〜3 | 元の値 0x00070620 → 書いた値 0x00071620（そのまま読めた）→ 戻した値 0x00070620。違いは bit12 だけ |
| GX_BW_PERF_VOTE（送信 0x0050041E） | ACK {0x0041031E, 0x0050041E, 0} |
| コマンドキュー r/w | 0xE4 → 0xE8 |
| 応答キュー r/w | 0x10 → 0x14 |
| デバッグキュー r/w | 0 / 0 |
| GCC 0x52000（投票） | 0x00E0057F（全段階で同じ）。**bit15 も bit16 も 0** |
| RSCC TCS0〜3 STATUS | すべての段階で 1（idle）。VOTE の後も RPMh への投票は残っていない |
| `AO_GPU_CX_BUSY_STATUS` / `STATUS2` | 0x30000000 / 0x12（全段階で同じ）。bit23（GPUBUSYIGNAHB）は 0 |
| GX GDSCR / GX HM | 0x00222001 / 0xC0（OFF のまま） |
| RSCC `SEQ_BUSY` / `REQ` / `ACK` | 最初から最後まで 0 |
| SMMU `FSR` | 0x400（fault なし） |

- GBIF QSB は、GX が OFF でも読み書きできた。CX 側のレジスタであることが確かめられた。
- GMU のログ：VOTE を受けてから ACK を返すまで約 0.9 ms（19.2 MHz とする）。その間に約 50 件の記録がある。新しい ID は 0x05、0x24、0x25、0x26、0x11。0x23 の番号には 0x108、0x15C、0x15D、0x20D、0xFF00F109 などがあり、値はすべて 0xDEADBA55。0x24 の値は (0xFF000005, 0xFFFF0000) と (0xFF000001, 0xFFFFFFFF)。中身の意味は不明 [U]。ファームウェアは投票を内部で処理したが、TCS も GX も動いていないので、RPMh には何も送っていないと見られる [I]。GX が OFF の間は投票を覚えておくだけ、という Linux の使い方と合う [I]。
- GCC の bit16（`gcc_gpu_gpll0_div_clk_src`）が立っていないので、GMU のクロックを 200 MHz にするには、先にこの投票を立てる必要がある。

### 9.12.2 GMU 200 MHz / hub 150 MHz の追加試験

bit11（0x800）を追加し、`EpiGpuProbe=0xE80 = 0x80 | 0x200 | 0x400 | 0x800` のときだけ、GCCのGPLL0_DIV投票とGMU/hubのRCG切り替えを実行する。bit11にbit7/9/10が伴わない指定は、ハードウェアアクセス前に `GpuProbeStatus=6` で拒否する。ワンショット解除・flushの失敗は7。`0x80` / `0x280` / `0x680` の手順・HFI診断形式は変更しない。

値の出典は本家 `gpucc-sc7280.c`、`gcc-sc7280.c`、`a6xx_gmu.c` のレジスタ・周波数設定の事実のみ。コードは取り込んでいない。GMU/hubの源はどちらもsource 6（GCC GPLL0_DIV）、CFGはGMUが0x602（分周1.5）、hubが0x603（分周2）。MND modeは0。源が300 MHzなら、それぞれ200 MHz / 150 MHzとなる [I]。PLL自体、GCC bit15、HFIメッセージには変更を加えない。

- 既存のRSCC・GMU設定とTCMコピーの後、SMMU Enableの直前に設定する。CM3 reset、GX GDSCとGX HMのOFF、cx_gmuブランチのCLK_OFF=0を再確認する。両RCGのCMD/CFGを保存し、試験の前提としてCFG=0（XO）かつUPDATE=0を要求する。前提不成立ならGCCにもRCGにも書かない。
- GCC vote（物理0x00152000）の写像は、このモードだけRWとする。ブレッドクラムのflush後、書く直前に共有レジスタを読み直し、bit16が0ならそのビットだけを立てて1回書く。直後に読み戻し、bit16が立ったことと、他ビットの変化を記録して10 µs待つ。元からbit16が1なら書かず、解除対象にも含めない。
- GMU、hubの順にCFGを書き、各CMDへ現在値にUPDATE bit0を足して書く。UPDATE直後から10 µs間隔で最大500 µs待ち、CMDのROOT_OFF=0とCFGの完全一致を確認する。UPDATEとpollの間にはレジストリflushを挟まず、待ち回数を記録する。最後に両RCGと子ブランチを再読する。成功した場合だけSMMU Enable、CM3解放、従来のHFIへ進む。
- 後始末では、CM3 resetと既存のidle確認、SMMU Disableの成功後に、hub→GMUの順で元CFG=0へ戻す。途中で書き込みが止まったshadow CFGも復元対象に含める。設定時のUPDATEが残っている場合は先に最大500 µs待ち、終わらなければCFGを書き換えずKeepCxに進む。両RCGの復元を試みた後、XOとUPDATE完了を新しい読み取りで確認できた場合だけ、GCC bit16を解除する。
- GCC解除でも書く直前にレジスタを読み直し、自分が立てたbit16だけをクリアする。既存の他ビットや、元から有効だったbit16は戻さない。解除直後の読み戻しと他ビットの差分も記録する。復元失敗時は追加した源の投票を残し、既存のstatus 8 / KeepCx=1でCX・マップ・メモリを保持する。CM3 resetやSMMU Disableで先に失敗した場合もクロック復元を試みず保持する。

共有GCCレジスタは外部ドライバとの原子的な更新を保証できない。他ビットのXORは読み戻しで観測した変化であり、競合や更新消失がなかった証明にはならない [U]。全体の元値を書き戻す処理やリトライは入れない。

追加診断（EpiDiag、REG_BINARYはlittle endian）：

| 値 | 内容 |
|---|---|
| `GpuGmuClockStatus` / `GpuGmuClockRestoreStatus`（REG_DWORD） | 設定・復元のNTSTATUS。未試行はSTATUS_NOT_FOUND。`GpuGmuStatus=12` はクロック設定失敗（CM3未解放）。復元にも失敗した場合は最終status 8。HFI側のstatusは従来どおり |
| `GpuGmuClockGcc`（REG_BINARY） | 9 DWORD＝36バイト。`{Before, AfterEnable, BeforeDisable, AfterDisable, EnableOtherXor, DisableOtherXor, AddedByUs, EnableWritten, DisableWritten}`。XORはbit16を除いた他ビットの差。最後の3値は0/1（AddedByUsは追加した履歴で、解除成功後も1）。未読の前半6値は0xFFFFFFFF。元からbit16が立っていればEnableWritten=0、AddedByUs=0、DisableWritten=0 |
| `GpuGmuClockRcgs`（REG_BINARY） | GMU、hubの順に各48バイト、合計96バイト。各12 DWORD：`{CmdOffset, CfgOffset, OriginalCmd, OriginalCfg, TargetCfg, SetCmd, SetCfg, SetPolls, RestoreCmd, RestoreCfg, RestorePolls, PendingPolls}`。offsetはGPU_CCからのバイト。SetPolls/RestorePollsはUPDATE後の10 µs待ち回数（0〜50）、PendingPollsは復元前に残っていたUPDATEの待ち回数（0〜50）。未取得は0xFFFFFFFF。タイムアウト時も最後のCMD/CFGを保持する |
| `GpuGmuClockBranches`（REG_BINARY） | 3行×3 DWORD＝36バイト。行は設定前、設定後、復元後。各行は `{cx_gmu (+0x1098), hub_cx_int (+0x1204), hub_aon (+0x1178)}` の読み戻し（CLK_OFFはbit31）。未読は0xFFFFFFFF |

クロック未到達ならバイナリ診断は空。既存の `GpuGmuHfiExtra` は0xE80でも採取し、stage 0/1/2/4のGCC voteでbit16の有効化、stage 3で復元後の値を確認できる。Messagesは740バイト、Queuesは224バイトのまま。GMUのログ採取も従来どおりで、AOタイムスタンプからCORE_FW_START/VOTEの受信→応答時間をv40/v41と比較する。速くなったことは実機で確認するまで未確定 [U]。

ブレッドクラム：0x6E0=前提と元RCGの保存、0x6E1=GCC投票、0x6E2/6E3/6E4=GMUのCFG/UPDATE/結果検証、0x6E5/6E6/6E7=hubの同処理、0x6E8=最終確認。復元は0x6F0/6F1/6F2がhub、0x6F3/6F4/6F5がGMU、0x6F6がXO確認とGCCの解除。UPDATE待ち中は直前のUPDATE番号を保持し、処理が戻れば後片付けの番号へ更新する。0x6FFは既存のKeepCx終了記録に予約済み。今回テスト・ビルド・署名・配置・実機実行は行っていない。

**結果（2026-11-08、v34-akat、Epinephrine v42 / 20.0.2.42、`EpiGpuProbe=0xE80`）：GMU 200 MHz／hub 150 MHz で全段階が成功** [P]。

| 項目 | 値 |
|---|---|
| `GpuGmuStatus` / `GpuGmuClockStatus` / `GpuGmuClockRestoreStatus` | 0 / 0 / 0 |
| `GpuGmuHfiStatus` / `GpuGmuHfiIdleStatus` / `GpuGmuKeepCx` / `GpuCxStatus` | 0 / 0 / 0 / 0 |
| GCC 0x52000 | 0x00E0057F → bit16 を立てて 0x00E1057F → 戻して 0x00E0057F。ほかのビットの変化（XOR）は前後とも 0 |
| GMU の RCG | CFG 0 → 0x602（UPDATE はすぐに 0、待ち 0 回）→ 0（待ち 1 回）。CMD は 0 のまま |
| hub の RCG | CFG 0 → 0x603（待ち 0 回）→ 0（待ち 0 回） |
| ブランチ（cx_gmu／hub_cx_int／hub_aon） | 0x6221 / 1 / 1 のまま（すべて ON） |
| HFI の 5 つのメッセージ | すべて ACK、error 0（v41 と同じ値） |
| GX / RSCC / TCS0〜3 / SMMU | OFF / idle / 1 / fault なし |

処理時間（GMU のログのタイムスタンプ。AO カウンタ 19.2 MHz とする）：

| 区間 | v41（XO） | v42（200 MHz） | 比 |
|---|---|---|---|
| 最初の記録から初期化の結果（0x21, 5, 0x100）まで | 122120 tick（約 6.4 ms） | 22137 tick（約 1.15 ms） | 約 5.5 倍 |
| PERF_TABLE の受信から ACK まで | 1200 tick | 200 tick | 6 倍 |
| CORE_FW_START の受信から ACK まで | 13911 tick（約 0.72 ms） | 1913 tick（約 0.10 ms） | 約 7.3 倍 |
| GX_BW_PERF_VOTE の受信から ACK まで | 17578 tick（約 0.92 ms） | 1721 tick（約 0.09 ms） | 約 10 倍 |

- GMU のクロックは 200 MHz で動いていると見られる [I]。XO との比は 10.4 倍。初期化の区間は待ち時間を含むので、比が小さい。
- VOTE の処理中のログの記録は、v41 の約 50 件から約 25 件に減った。v41 では同じ並び（0x23 の 0x0A／0x15C／0x10B、0x25、0x26 など）が 2 回出ていた。何かを待つ繰り返しの回数が減ったと見られる [U]。
- GCC の共有レジスタへの書き込みで、ほかのビットは変わらなかった。Windows の GCC ドライバとぶつかった様子もない。
- これで §9.12 の 7 の 1〜3 が終わった。残りは 4（OOB の GPU_SET で GX を入れ、slumber で止める）。

### 9.13 GX を初めて入れる手順と止め方（本家 Linux、A635 = 7c3、非 legacy）

事実の出典は本家 Linux の `a6xx_gmu.c`、`a6xx_gpu.c`、`a6xx_hfi.c/.h`、`a6xx_gmu.xml`、`a6xx.xml`、`gpucc-sc7280.c`、`kodiak.dtsi`。行番号は手元の参照コピーのもの。コードは持ち込まない。

**1. GX を入れるのは GMU のファームウェア** [P]
- `gpucc-sc7280.c` の `gx_gdsc`（GDSCR 0x100C、CLAMP_IO 0x1508）の `power_on` は `gdsc_gx_do_nothing_enable`。CPU 側は GX GDSC を操作しない。GMU の DT ノードは `power-domains = cx, gx` だが、`gx` は復旧のときにしか使わない（§9.12 の 1）。
- GX の電源レール（RPMh の gfx.lvl）への投票も GMU が RSCC の TCS を通して行う。Linux が CPU から GX のレールに投票することはない。
- **未確認の前提** [U]：Linux は `a6xx_gmu_rpmh_init` で GPU PDC に `PDC_GPU_SEQ_START_ADDR=0`、`PDC_GPU_ENABLE_PDC=0x80000001` を書く（§9.10）。この電話では PDC を読むだけでリセットするので書けない。PDC が有効になっていなければ、TCS の投票が RPMh に届かず、GX のレールが上がらないおそれがある。今の電話の PDC の状態はわからない。OOB の ACK が来ない、または GMU のログにエラーが出るなら、これが第一の候補。

**2. GX が入ったかどうかの見分け方** [P]
- `a6xx_gmu_gx_is_on`（95 行）：`GMU_SPTPRAC_PWR_CLK_STATUS`（0x1F8D0）の bit6（GX_HM_GDSC_POWER_OFF）と bit7（GX_HM_CLK_OFF）がどちらも 0 なら ON。今の安全策（`0x1F8D0 & 0xC0 == 0xC0` を OFF とする）と同じビット。
- あわせて GPU_CC の GX GDSCR（0x100C）の bit31（PWR_ON）も見る。v40〜v42 では 0x00222001（OFF）。

**3. OOB の GPU_SET（非 legacy）**（364〜492 行）[P]
- 要求：`HOST2GMU_INTR_SET`（0x1F994）に bit30 を書く。
- 応答：`GMU2HOST_INTR_INFO`（0x1F992）の bit31 を待つ（100 µs 間隔、最大 10 ms）。そのあと `GMU2HOST_INTR_CLR`（0x1F991）に bit31 を書く。時間切れでも CLR は書く。
- 解除：`HOST2GMU_INTR_SET` に bit31 を書く。解除には応答を待たない。
- Linux はこの間（`hw_init`）に GX 側のレジスタ（RBBM、CP など）を設定する。**最初の試験では GX 側のレジスタには触らず、入ったことを確かめるだけにする**のが安全 [I]。
- 7c3 のアイドル状態は ACTIVE（§9.12 の 3）なので、OOB を解除しても GMU は自分から GX を落とさない [I]。落とすのは PREPARE_SLUMBER。

**4. 止め方（`a6xx_gmu_shutdown`、1427 行。OOB を済ませた場合）** [P]
1. `wait_for_idle`：`RPMH_POWER_STATE`（0x1F8EC）が 0（ACTIVE）になるまで待つ。
2. `bus_halt`（a6xx_gpu.c 2083 行、`gx_off = false`）：
   - `GBIF_HALT`（GPU の dword 0x3C45）= 1（クライアントの停止）→ `GBIF_HALT_ACK`（0x3C46）の bit0 を待つ。
   - `GBIF_HALT` = 2（AXI の停止）→ `GBIF_HALT_ACK` の bit1 を待つ。
   - `GBIF_HALT` = 0（明示的に戻す必要がある）。
   - Linux の `spin_until` は時間の上限が長い。こちらでは上限を決めて待つ [I]。
   - `RBBM_GBIF_HALT`（0x0016／ACK 0x0017）は GX 側のレジスタで、GPU が固まったとき（`gx_off = true`）にしか使わない。
3. `notify_slumber`（577 行）：
   - `POWER_COUNTER_ENABLE`（0x1F840）= 0。
   - SPTP の無効化は legacy だけ（`a6xx_sptprac_disable` は非 legacy ではすぐ戻る、525 行）。
   - `PREPARE_SLUMBER`（id 33）：3 dword `{header, bw = 0, freq = 0}`。今の順番なら seq 6、header は `(6 << 20) | (3 << 8) | 33` = 0x00600321。
   - `AO_AHB_FENCE_CTRL`（0x23B10）= 0。
   - 7c3 は `CX_FALNEXT_INTF`（0x1F8F1）= 1（GEMNoC の対策）。
4. `AO_GPU_CX_BUSY_STATUS`（0x23B0C）の bit23 が 0 になるのを待つ（100 µs 間隔、最大 10 ms）。失敗してもエラーを出すだけで先に進む。
5. HFI を止める（キューが空かを確かめるだけ）。割り込みのマスク（0x23B06、0x1F993）を全部立てる。
6. `CM3_SYSRESET` = 1。
7. `rpmh_stop`（648 行）：`RSCC_CONTROL_REQ`（0x23B07）= 1 → RSCC の `RSC_STATUS0_DRV0`（dword 0x004）の bit16 を待つ（100 µs 間隔、最大 10 ms）→ REQ = 0。RSCC だけで、PDC には触らない。今の後片付けにはまだない。

**5. うまくいかないとき（`a6xx_gmu_force_off`、1139 行）** [P]
- 順番：`PWR_COL_KEEPALIVE`（0x1F8C3）= 0 → HFI を止める → 割り込みを止める → SPTP（非 legacy では何もしない）→ `CX_FALNEXT_INTF` = 1 → `rpmh_off`（TCS0〜3 の STATUS の bit0 を待つ）→ `AHB_FENCE_STATUS_CLR`（0x23B14）= 7、`AO_AHB_FENCE_CTRL` = 0 → `CM3_SYSRESET` = 1 → `bus_halt(gx_off = true)` → GPU のソフトリセット（`RBBM_SW_RESET_CMD` 0x0043 に 1、100 µs 以上待つ）→ `rpmh_stop`。
- `bus_halt(true)` とソフトリセットは GX 側のレジスタに触る。GX の状態がわからないときに触ると、バスが固まるおそれがある [U]。最初の試験では、GX が OFF に戻らなかったら force_off をせず、今の KeepCx（CX とすべてを残す）で止めるのが安全 [I]。電話を再起動すれば元に戻る。

**6. 試験の組み立て（案）**
- `0xE80` に新しいビット（例：bit12 = 0x1000、合計 `0x1E80`）を足す。VOTE の ACK のあとに次の順で行う。
  1. 記録：GX GDSCR、0x1F8D0、`RPMH_POWER_STATE`、TCS0〜3、RSCC `SEQ_BUSY`、GPU_CC の PLL0 の MODE（0x000、読むだけ）。
  2. OOB の GPU_SET を送り、ACK を待つ。待ちの回数を記録する。
  3. 記録（同じ項目）。GX が ON になったか、TCS が動いたか、PLL0 が動いたか。
  4. OOB を解除する。
  5. 4 の止め方：idle 待ち → GBIF の halt → PREPARE_SLUMBER → BUSY 待ち → HFI を止める → CM3 の reset → `rpmh_stop`。
  6. 記録。そのあと今のアイドル確認（GX OFF、RSCC idle）。条件が合わなければ KeepCx。
- OOB の ACK が来なかった場合も、解除を書き、PREPARE_SLUMBER を試してから CM3 の reset に進む。GX が OFF のままなら、今の後片付けで終われる。
- GMU のログ（0x1000 バイト）は記録が増えるので、足りなくなるかもしれない。2 ページ目まで読むとよい [I]。
- GMU を扱うコードはユーザーが書く。

### 9.13.1 OOB GPU_SET・slumber・rpmh_stop 試験の実装と結果

bit12 `EPI_GMU_PROBE_GX_ON=0x1000` を追加した。`EpiGpuProbe=0x1E80`（bit7/9/10/11/12）のみ、HFI 5通の成功後に OOB GPU_SET と解除、PREPARE_SLUMBER を実行し、CM3 reset 後に rpmh_stop を行う。bit12に前提の4ビットが伴わない指定はハードウェアアクセス前に `GpuProbeStatus=6` で拒否する。bit12もワンショット解除とflush確認の対象。既存モードはOOB/slumber/rpmh_stopを実行しない。

- OOB要求前に古いbit31のACKを消す。HOST2GMU_INTR_SETへbit30を書いたらAttempted=1とし、INFO bit31を100 µs×100まで待つ。ACKの有無にかかわらずCLR bit31と解除（HOST2GMU_INTR_SET bit31）を必ず書く。
- OOBを送った場合は、結果にかかわらずslumber手順を試す。ACTIVE待ち→GBIF HALT=1 / ACK bit0待ち→HALT=2 / ACK bit1待ち→HALT=0→POWER_COUNTER_ENABLE=0→PREPARE_SLUMBER→AO_AHB_FENCE_CTRL=0 / CX_FALNEXT_INTF=1→CX_BUSY bit23の解除待ち→コマンド/応答キューの空確認。HALT各段は10 µs×1000、ACTIVE/BUSYは100 µs×100まで。HALTとBUSYの時間切れでも後続へ進む。HALT=0は必ず書く。
- PREPARE_SLUMBER は既存GmuHfiExchangeで id=33、seq=6、3 DWORD `{header,0,0}`、header=0x00600321。最初のHFI 5通が失敗した場合はOOBもslumberも実行しない。slumberの失敗時も残りの停止処理とログ採取を続ける。
- CM3 resetの成功確認後にREQ=1、RSCC STATUS0 bit16を100 µs×100まで待ち、成否にかかわらずREQ=0へ戻す。rpmh_stopの失敗は記録し、最終判断は既存のidle確認（CM3 reset、GX OFF、RSCC SEQ_BUSY/REQ/ACK=0）に任せる。この条件は変更しない。
- POWER_COUNTER_ENABLEの元値を保存し、0以外ならGMU setupを復元する箇所で書き戻して比較する。元値0なら追加の復元書き込みはしない。復元失敗はstatus 8 / KeepCx。ログ領域は既存の0x4000バイトで足りるため確保量は変えず、全モードの `GpuGmuLog` 採取量を0x2000へ拡張した。0x1E80ではslumber後・reset前にログを取る。
- OOB要求後のACKクリア・解除、HALT=0、REQ=0はブレッドクラム保存が失敗しても実行する。最初の保存失敗をBreadcrumbStatusに記録する。OOB/slumber中の保存失敗はstatus 13の対象に含める。reset後のrpmh_stopの成否は記録のみとし、idle確認の扱いを維持する。

`GpuGmuGx`（REG_BINARY、little endian、340バイト）：先頭25 DWORDと、続く `Snap[5][12]`（60 DWORD、240バイト）。0x1E80でcleanupとkeepの両経路から保存する。OOB未到達でも要求モードの記録を残し、他モードでは空データ。

先頭25 DWORDの順序は次のとおり：

`{Attempted, OobStatus, OobPolls, OobInfo, HaltStatus, HaltPolls[2], HaltAck[2], SlumberStatus, BusyStatus, BusyPolls, PowerCounterOriginal, QueueEmpty[2], RpmhStopStatus, RpmhStopPolls, IdleStatus, IdlePolls, IdleLast, BusyLast, RpmhStopLast, BreadcrumbStatus, PowerCounterSaved, PowerCounterRestoreStatus}`。

StatusはNTSTATUSで、未試行はSTATUS_NOT_FOUND（BreadcrumbStatusは保存失敗なしなら0）。未読値・未試行のPolls・QueueEmptyは0xFFFFFFFF。Attempted/PowerCounterSavedは0/1、QueueEmptyは取得済みなら0/1。IdleStatus/Polls/Lastはslumber前のACTIVE待ち、BusyLastとRpmhStopLastは各待ちの最後の値。Pollsは待ち回数で、OOB/ACTIVE/BUSY/rpmh_stopは100 µs単位、HALTだけ10 µs単位。PowerCounterRestoreStatusは元値0または未保存なら未試行のまま。

Snapの各行は `{Stage, GxGdscr, GxHm, RpmhPower, Tcs0, Tcs1, Tcs2, Tcs3, SeqBusy, Status0, CxBusy, Pll0Mode}`。Stage 0=OOB前、1=ACK待ち終了・解除前、2=解除/slumber後・CM3 reset前、3=reset/rpmh_stop後、4=最終idle確認後（KeepCxへ進む場合も採取）。段階ごとに既存のブレッドクラムを1回使い、読み取り項目ごとの更新はしない。

HFIの現在の診断は全モードで Messages が6件×148＝888バイト、Queues が9段×28＝252バイト。Messages[5]がSLUMBER、Queue stage 7がslumber/BUSY/キュー確認後、stage 8がreset後。未指定メッセージのStatusはSTATUS_NOT_FOUND、未到達キューは0xFFFFFFFF。Power/Rscc/Extraの形は維持し、0x1E80のstage 1はOOB/slumberを済ませた後になる。v41/v42の740バイト・224バイト（reset stage 7）は過去の形式。

| ブレッドクラム | 処理 |
|---|---|
| 0x7C0 | 古いACK bit31をクリア、Snap 0 |
| 0x7C1 / 0x7C2 | OOB bit30要求 / ACK待ち（100 µs×100） |
| 0x7C3 / 0x7C4 | ACK bit31をクリア、Snap 1 / bit31でOOB解除 |
| 0x7D0 | ACTIVE待ち（100 µs×100）、記録のみ |
| 0x7D1 / 0x7D2 | HALT=1 / ACK bit0待ち（10 µs×1000） |
| 0x7D3 / 0x7D4 | HALT=2とACK bit1待ち / HALT=0（必須） |
| 0x7D5 | POWER_COUNTER_ENABLEの保存と0設定 |
| 0x7E0〜0x7E3 | PREPARE_SLUMBERのキュー公開、doorbell、応答待ち、割り込みクリア |
| 0x7F0 / 0x7F1 | FENCE_CTRL=0・FALNEXT=1 / CX_BUSY bit23待ち（100 µs×100） |
| 0x7F2 | キュー空確認、Queue stage 7、Snap 2 |
| 0x7F4 / 0x7F5 / 0x7F6 | reset後にREQ=1 / STATUS0 bit16待ち（100 µs×100） / REQ=0（必須）、Snap 3 |
| 0x7F3 | 既存のidle確認後にSnap 4 |
| 0x7F8 | 元のPOWER_COUNTER_ENABLEが0以外の場合のみ復元 |

待ちループ内ではブレッドクラムを書かない。設定・待ち開始・後続処理への移行時にだけ更新する。

結果コード13（EPI_GMU_E_GX）はOOB/slumberに失敗したがGX OFFに戻って通常の後片付けを完了した場合。成功は0。HALT・ACTIVE・BUSYの時間切れとrpmh_stopの失敗だけでは13にせず、個別診断で確認する。どの経路でもGXがOFFに戻らない、idle確認に失敗、または後片付けに失敗した場合は8 / KeepCx=1で全資源を保持する。force_off、RBBM/CP、RBBM_GBIF_HALT、GPU PDCには触らない。

shimにはOOB ACK、GBIF HALT ACK、RSCC sleep完了の応答と、OOB/slumberでのGX ON/OFFの模擬状態を追加した。今回テスト・ビルド・署名・配置・実機実行は行っていない。

**結果（2026-11-08、v34-akat、Epinephrine v43 / 20.0.2.43、`EpiGpuProbe=0x1E80`）：GX の電源が初めて入り、slumber で切れた。後片付けは RSCC の SEQ_BUSY のため KeepCx** [P]。

| 項目 | 値 |
|---|---|
| `GpuGmuStatus` / `GpuGmuKeepCx` / `GpuCxStatus` | 8 / 1 / 16 |
| `GpuGmuHfiStatus` / `GpuGmuHfiIdleStatus` | 0 / 0xC00000B5（時間切れ） |
| OOB | Status 0、Polls 0、INFO 0x80000000（ACK あり） |
| GBIF HALT | ACK 0x3 / 0x3（どちらも 0 回目で成立） |
| PREPARE_SLUMBER（送信 0x00600321） | ACK {0x00510321, 0x00600321, 0} |
| CX_BUSY bit23 待ち | 0 回目で成立（0x30000000） |
| キューの空確認 | コマンド・応答とも空。コマンド r/w = 0xEC、応答 r/w = 0x18 |
| rpmh_stop | Status 0、Polls 0、STATUS0 = 0x01010006 |
| POWER_COUNTER_ENABLE の元値 | 0（復元なし） |
| SMMU `FSR` | 0x400（fault なし） |
| BreadcrumbStatus | 0 |

Snap（`GxGdscr`、`GxHm`=0x1F8D0、`RpmhPower`、TCS0〜3、`SeqBusy`、`Status0`、`CxBusy`、`Pll0Mode`）：

| Stage | GxGdscr | GxHm | RpmhPower | TCS0〜3 | SeqBusy | Status0 | CxBusy | Pll0Mode |
|---|---|---|---|---|---|---|---|---|
| 0 OOB 前 | 0x00222001 | 0xC0 | 0 | 1/1/1/1 | 0 | 0x01000000 | 0x30000000 | 0xD8000005 |
| 1 ACK 後 | **0xF8222800** | **0** | 0 | 1/1/1/1 | 0 | 0x01000000 | 0x30000000 | 0xD8000005 |
| 2 slumber 後 | 0x00222801 | 0xC0 | **0xF** | 1/1/1/1 | 0 | 0x01000000 | 0x30000000 | 0x08000004 |
| 3 reset・rpmh_stop 後 | 0x00222801 | 0xC0 | 0xF | 1/1/1/1 | **1** | **0x01010006** | 0x71000000 | 0x08000004 |
| 4 idle 確認後 | 0x00222801 | 0xC0 | 0xF | 1/1/1/1 | 1 | 0x01010006 | 0x71000000 | 0x08000004 |

- **GX が ON になった**：OOB GPU_SET の ACK のあと、GX GDSCR の bit31（PWR_ON）が立ち、SW_COLLAPSE（bit0）が 0、0x1F8D0 の bit6/7 が 0。`GX_BW_PERF_VOTE` だけ（Stage 0）では GX は OFF のままで、OOB で入った。
- **slumber で GX が OFF に戻った**：GDSCR 0x00222801、0x1F8D0 = 0xC0、`RPMH_POWER_STATE` = 0xF（SLUMBER）。GPU_CC PLL0 の MODE も 0xD8000005 から 0x08000004 に変わった。PLL0 は OOB 前から動いていた。VOTE のときにファームウェアが起こしたと見られる [U]。
- TCS0〜3 は全段で idle（1）。投票の途中を捉えていないだけかもしれない [U]。GPU PDC に触れずに GX が入ったので、gfx レールの投票は AOP 側の PDC などで届いていると見られる [I]。
- **KeepCx の原因**：rpmh_stop のあと、RSCC の `SEQ_BUSY` が 1、STATUS0 が 0x01010006 のまま。既存の idle 確認は SEQ_BUSY=0 を求めるため、10 ms で時間切れになった。本家 Linux の `a6xx_rpmh_stop`（a6xx_gmu.c 650 行）は STATUS0 bit16 だけを待ち、REQ=0 に戻して `PDC_SLEEP` の印を付ける。SEQ_BUSY が 0 になるのを待つのは、次に起こすときの `a6xx_rpmh_start`（620 行：REQ=bit1 → ACK bit1 → SEQ_BUSY=0 → REQ=0）。したがって、rpmh_stop のあとに SEQ_BUSY=1 なのは RSC の sleep 状態と見られる [I]。
- CX_BUSY は Stage 3 で 0x71000000 に変わった（bit24 と bit30 が増えた）。意味はまだ調べていない [U]。
- ファームウェアのログ（0x2000 バイト）：VOTE の受信（0x0080B788）の直後に種類 0x05、0x24、0x25、0x11、0x26 の記録がある。OOB は約 6.7 ms 後（0x0082B637〜）、PREPARE_SLUMBER は 0x008884C6 に受信し、種類 0x07 の記録のあと 0x00510321 で ACK した。
- 後片付けは KeepCx で止まったので、SMMU の disable、クロック・GBIF・RSCC・setup の復元は実行していない（各 RestoreStatus は 0xC0000225）。CX は ON のまま、CM3 は reset のまま、RSCC は sleep 状態。
- 次：rpmh_stop のあとの idle 確認を Linux に合わせて変える案（STATUS0 bit16 が立ち、REQ=0、GX OFF、CM3 reset なら SEQ_BUSY=1 を許す）。次の起動の前に rpmh_start の手順を入れるかどうかも決める。試験の前に電話を再起動し、RSCC と CX の状態を消しておく。

### 9.13.2 rpmh_stop 後の sleep 許容と次回起動の扱い（実機未実行）

v43の停止結果に合わせ、今回の実行で `RSCC_CONTROL_REQ=1` を実際に書いた場合だけ、idle確認でRSCCのsleep状態を許容するよう変更した。REQ書き込み前にブレッドクラム保存が失敗した場合や、OOB/rpmh_stopを実行していないモードには適用しない。rpmh_stopの待ちが時間切れでも、その後のidle待ち中に下記条件が成立すれば受け入れる。

- 共通条件：CM3_SYSRESET=1、REQ=0、GX GDSCRのPWR_ON=0・SW_COLLAPSE=1、GX HMのbit6/7がともに1。
- 通常経路：従来どおりSEQ_BUSY=0かつACK=0。
- sleep経路：今回rpmh_stopの要求を発行済み、SEQ_BUSY=1、STATUS0 bit16=1。共通条件は緩めず、sleep経路ではACK=0を追加条件にしない。SEQ_BUSYの他の値や、sleep完了bit16がない状態は許容しない。

この条件でidle確認が通れば、SMMU Disable、クロック・GMU setup・GBIF・RSCCの復元へ進む。復元の順番・比較・失敗時のKeepCxは変更していない。v43で止まっていたidle判定を修正するものであり、未実行だった復元処理が実機で成功するかは別途確認する必要がある。

次回起動に `rpmh_start` は追加しない。現在のプローブは `EpiGpuCxTest` が開始時にCX collapseを要求する単発試験で、CXを保持したまま再開する運用は扱わない。一方、CX collapseでRSCCのsleep状態も消えることは仮定せず、RSCC初期化の前に読み取りで確認する。

追加診断 `GpuGmuRsccEntry`（REG_BINARY、little endian、16バイト）は `{Status0, SeqBusy, ControlReq, ControlAck}`。ブレッドクラム0x680で採取し、STATUS0 bit16=0・SEQ_BUSY=0・REQ=0・ACK=0がそろわなければ、RSCCへ書く前に `EPI_GMU_E_PRECOND=1` / STATUS_INVALID_DEVICE_STATEで停止する。未到達なら空データ。これにより、再起動やCXの再投入後にもsleepが残った場合、未実装のwake手順で上書きせずに状態を記録できる。warm resumeが必要になった場合に、REQ bit1→ACK bit1→SEQ_BUSY=0→REQ=0を別の変更として実装する。

既存のGpuGmuGx（340バイト）、Messages（888バイト）、Queues（252バイト）の形式は維持する。Gx Snap 3/4とHfiRscc stage 2で、sleepの状態とidle判定後の状態を比較できる。shimもrpmh_stop後にSEQ_BUSY=1を保持するよう変更した。今回、電話の再起動・テスト・ビルド・署名・配置・実機実行は行っていない。

### 9.13.3 RSCC STATUS0 の復元比較マスク（実機未実行）

RSCC復元（0x6B0以降）のSTATUS0（dword 0x004）だけ、比較マスクを0x01000000に変更した。今回変更したbit24が元の値に戻ったことを確認し、sleep後のbit16/bit2/bit1などの状態ビットの差は復元失敗としない。他の9項目は従来どおり全ビットで比較する。初期化時の比較は変更しない。

`GpuGmuRsccSetup` のRestoredにはマスク前の生値を保存する。10レコード×20バイト＝200バイトの形式、元値を書き戻す処理、失敗時のKeepCxの扱いは維持する。例えば元値0に対する読み戻し0x00010006は比較成功、bit24が残った0x01010006は比較失敗となる。眠っているRSCCへの復元書き込みの実際の挙動は、まだ検証していない。今回、電話の再起動・テスト・ビルド・署名・配置・実機実行は行っていない。

**結果（2026-11-08、v34-akat を再起動した直後、Epinephrine v44 / 20.0.2.44、`EpiGpuProbe=0x1E80`）：idle の判定は通った。SMMU の Disable で失敗して KeepCx** [P]。

- `GpuGmuRsccEntry` = {0, 0, 0, 0}。電話を再起動すると、RSCC は起きた状態に戻っていた。
- GX の ON→OFF、HFI の 6 通の ACK、Snap 0〜4 は v43 とまったく同じ値で、再現した。
- rpmh_stop のあとは SEQ_BUSY=1、STATUS0=0x01010006。sleep の経路で idle と判定された（`GpuGmuHfiIdleStatus=0`）。
- そのあと `EpiSmmuDisable` が 0xC0000185（STATUS_IO_DEVICE_ERROR）で失敗した。`GpuGmuStatus=8`、`KeepCx=1`。WindowReady の失敗（0xC0000184）でも Sync の時間切れ（0xC00000B5）でもないので、Disable の中の Write の読み戻しが合わなかったと見られる。v37〜v42 では同じ Disable が通っていた。
- `GpuSmmuBadWrite` は Enable が失敗したときにしか保存されないので、どのレジスタかはわからない。ブレッドクラムも 0xFFFF で上書きされている。
- そのため、クロック、GBIF、RSCC、setup の復元は実行されていない。SMMU `FSR` は 0x400（fault なし）。
- 次：Disable が失敗したときも `EpiSmmuQueryLastError` の内容を `GpuSmmuBadWrite` に保存する。実行の前には電話を再起動する。

**結果（v45 / 20.0.2.45、再起動直後、`EpiGpuProbe=0x1E80`、Disable が失敗したときの `GpuSmmuBadWrite` を追加した版）：Disable は CBAR0 の書き戻しで失敗** [P]。

- `GpuSmmuBadWrite` = {Step 0x531, Offset 0x1000, Value 0, Readback 0x0001F300}。
- 0x1000 は SMMU の GR1 の `CBAR0`（`ConfigOffsets[1]`）。Enable で書いた 0x1F300 を元の値 0 に戻そうとしたが、書き込みが効かず 0x1F300 のまま読めた。
- その前の SMR の無効化（0x520）、SCTLR=0（0x521）、TLB の Sync（0x522）、`CBA2R0`（0x1800）の書き戻し（0x530）は通っている。
- `CBAR0` の書き戻しは v37〜v42 では通っていた。GX の ON/OFF、slumber、rpmh_stop のどれかのあとで、`CBAR0` だけが書けなくなったと見られる [I]。ハイパーバイザが `CBAR` を管理していて、条件によって書き込みを止めている可能性がある [U]。
- RSCC の状態、GX の ON→OFF、HFI の結果は v44 と同じ。`GpuGmuRsccEntry` = 0。SMMU `FSR` は 0x400。

### 9.13.4 CBAR0の段階別読み取りとDisable復元全項目の診断（実機未実行）

CBAR0をいつ書けなくなるか切り分けるため、既存のGX Snapと同じ5段階（0=OOB前、1=GX ONのACK待ち終了後、2=slumber後、3=reset/rpmh_stop後、4=idle確認後）で読む。`EpiSmmuQueryCbar()` はSMMUの生きた写像とCX/ブランチを確認してからCBAR0（SMMUバイトoffset 0x1000）を読むだけで、状態を変えない。段階途中にCBAR0を書き直す試験は入れていない。

Disableは、WindowReady、SMR0の無効化（0x520）、CB0停止（0x521）、TLB同期（0x522）がすべて成功した後に限り、ConfigOffsetsの11項目を最後まで復元して結果を記録する。CBAR0で読み戻しが合わなくても残り9項目へ進む。変更するoffsetと値は従来と同じで、TCR2の比較マスクも維持する。書き込み前のブレッドクラム保存・flushが失敗した場合は、書き込みを続けず停止する。

読み戻し不一致は最初の失敗statusを返し、1項目でも失敗したら最後のSCTLR/SMR復元（0x53B/0x53C）やReleaseHardwareは実行しない。CB/streamは停止したまま、ctx・ページテーブル・データ・CXを保持してstatus 8 / KeepCxへ進む。停止境界や同期の失敗でも従来どおり即停止する。これは翻訳が止まった状態で既存の設定レジスタへの復元だけを続ける変更で、全不一致を成功扱いにする変更ではない。

追加診断（EpiDiag、REG_BINARY、little endian）：

| 値 | 内容 |
|---|---|
| `GpuSmmuCbar` | 5レコード×12バイト＝60バイト。各 `{Stage, QueryStatus, Cbar0}`。QueryStatusはNTSTATUS、未到達はSTATUS_NOT_FOUND、未読値は0xFFFFFFFF。0x1E80のcleanup/keepの両経路で保存する。GPU/GX診断の既存構造体サイズは変更しない |
| `GpuSmmuDisableWrites` | 最後に到達したConfigOffsets復元の試行を、成功も含めて最大11レコード×28バイト＝308バイトで保存する。各 `{Step, Offset, Value, Readback, CmpMask, Status, Written}`。OffsetはSMMU 0x03DA0000からのバイト、StatusはNTSTATUS。Written=1が実際に書いた項目、0は書き込み前に停止した項目でReadback=0xFFFFFFFF。復元ループ未到達なら空 |

レコード順はCBA2R0（0x1800）、CBAR0（0x1000）、TCR2（0x10010）、TCR（0x10030）、TTBR0 LO/HI（0x10020/24）、TTBR1 LO/HI（0x10028/2C）、MAIR0/1（0x10038/3C）、S2CR0（0xC00）。失敗行はStatusで抽出でき、マスクで許容された生値の差もReadback/CmpMaskで確認できる。初期停止や最後のSCTLR/SMRで止まった場合の最初の不一致は、従来の `GpuSmmuBadWrite` に残す。

`EpiSmmuQueryDisableWrites()` は保持した記録をソフトウェアだけでコピーするAPIで、成功したDisable後もctx破棄までは取得できる。Enable内のrollbackの記録も、Enable失敗時に保存する。`GpuSmmuBadWrite` は引き続きctx寿命中の最初の不一致だけを保持する。Enable成功後の通常Disableでは、今回の復元記録から各項目を確認する。

rpmh_stopを省く試験、OOBだけでslumberを省く試験、GX/RBBM/CPやPDCへの新しいアクセスは追加していない。テスト用GMU stubには新しいquery APIの受け口を追加した。今回テスト・ビルド・署名・配置・実機実行は行っていない。

**結果（2026-11-08、v34-akat を再起動した直後、Epinephrine v46 / 20.0.2.46、`EpiGpuProbe=0x1E80`）：書き戻せないのは `CBAR0` だけ。値はどの時点でも変わらない** [P]。

- `GpuSmmuCbar`：5 つの時点（Stage 0〜4）とも、Query は成功、`CBAR0` = 0x0001F300（Enable で書いた値）。GX の ON/OFF、slumber、rpmh_stop のどれでも変わらない。
- `GpuSmmuDisableWrites`：11 項目のうち、合わなかったのは 0x531（`CBAR0`、元の値 0 → 読み戻し 0x1F300）だけ。ほかの 10 項目は元の値どおりに読み戻せた。
- 元の値は、`CBA2R0` が 0、`CBAR0` が 0。CB0 のほかのレジスタは 0x40030077、0x18B3028B、0xD7BBEEFB などで、規則性のない値だった。リセットのあとに初期化されていない値と見られる [I]。
- **見直し**：失敗した v44〜v46 は、どれも電話を再起動した直後の実行で、`CBAR0` の元の値は 0 だった。`CBAR0` の書き戻しが通った v32〜v42 は、同じ起動の中で続けて実行したもので、そのときの元の値は記録していない。
- `CBAR` = 0 は TYPE（bit17:16）= 0、つまり stage 2 の context を意味する。この SMMU は stage 1 だけ（IDR0 = 0x4C017E06）なので、0 という値を受け付けず、書き込みが無視されていると考えられる。この場合、原因は GX ではない [I]。
- 確かめ方：再起動した直後に、GX を使わない `0xE80` を 1 回実行する。Disable がまた 0x531 で失敗すれば、GX とは無関係だとわかる。

**確認（v46、再起動直後、`EpiGpuProbe=0xE80`、GX なし）：同じく 0x531 の `CBAR0` で失敗。GX とは関係ない** [P]。

- `GpuSmmuBadWrite` = {0x531, 0x1000, 0, 0x1F300}。ほかの 10 項目は通った。HFI と idle の判定は 0、`GpuGmuStatus=8`、`KeepCx=1`。
- CB0 の元の値は、一部のビットが v46 の `0x1E80` のときと違っていた（TCR 0x18B3028B → 0x18BF0A83 など）。初期化されていない値であることと合う [I]。
- 結論：電話を再起動した直後の 1 回目は、`CBAR0` の元の値が 0（TYPE=0）なので、書き戻しが必ず失敗する。v32〜v42 で通ったのは、同じ起動の中で続けて実行していたためと見られる [I]。GX の ON/OFF、slumber、rpmh_stop の手順は、後片付けの失敗の原因ではない。

### 9.13.5 CBAR0の復元元がTYPE=0の場合の扱い（実機未実行）

案1を採用し、DisableのConfigOffsets復元で、CBAR0（SMMUバイトoffset 0x1000）の保存値がTYPE=0の場合だけ比較マスクを0にする。TYPEはbit17:16（マスク0x00030000、照合元は [Linux arm-smmu.h](https://kernel.googlesource.com/pub/scm/linux/kernel/git/lpieralisi/linux/+/bc139119a1708ae3db1ebb379630f286e28d06e8/drivers/iommu/arm-smmu.h) の定義）。このデバイスは確認済みのS1専用レイアウトを前提にしており、TYPE=0への読み戻し不一致を失敗にしない。

元の値を書いて読み戻す処理は維持する。`GpuSmmuDisableWrites` の該当行に Value=保存値、Readback=生値、CmpMask=0、Written=1、Status=0を残すため、値が変わらなかったことも確認できる。Enable時や元のTYPEが0以外の場合、他の10項目、SMR無効化・SCTLR停止・TLB同期の条件は変更しない。書き込み前のブレッドクラム保存・flush失敗は引き続き失敗として止め、未書き込み行はWritten=0で記録する。SCTLR/SMRの最後の復元や資源解放は、許容対象以外の比較と処理がすべて成功した場合だけ行う。

`GpuSmmuBadWrite` は許容された差分をエラーにせず、その他の最初の不一致を従来どおり保持する。既存診断の形式・サイズは変更しない。今回テスト・ビルド・署名・配置・実機実行は行っていない。

**結果（2026-11-08、v34-akat を再起動した直後、Epinephrine v47 / 20.0.2.47、`EpiGpuProbe=0x1E80`）：GX の ON→OFF から後片付けまで、すべて成功** [P]。

| 項目 | 値 |
|---|---|
| `GpuGmuStatus` / `GpuGmuKeepCx` / `GpuCxStatus` | **0 / 0 / 0** |
| `GpuGmuHfiStatus` / `GpuGmuHfiIdleStatus` | 0 / 0（sleep の経路） |
| `GpuGmuDisableStatus` | 0 |
| RSCC / GBIF / クロックの復元 | すべて 0 |
| `GpuGmuRsccEntry` | {0, 0, 0, 0} |

- GX：Snap 1 で GDSCR 0xF8222800、0x1F8D0 = 0（ON）。Snap 2 で 0x00222801、0xC0、`RPMH_POWER_STATE` = 0xF（OFF）。v43〜v46 と同じ値。
- `GpuSmmuDisableWrites`：0x531 の `CBAR0` は、比較マスク 0（TYPE=0 の元の値）で通った。読み戻しは 0x1F300 のまま。ほかの 10 項目は全ビットが一致した。
- RSCC の STATUS0 の復元：読み戻しは 0x00010006。比較するのは bit24 だけなので通った。
- 電話を再起動した直後の 1 回目で、GMU の起動 → HFI 6 通 → GX ON → slumber で GX OFF → rpmh_stop → SMMU Disable → 全復元 → CX OFF まで、初めて最後まで通った。
- 次：GX が ON の間に、GX 側のレジスタ（chip id など）を読むだけの試験。GPU 本体のレジスタに触れるのは初めてになる。

### 9.14 GX 側のレジスタを初めて読む試験の計画（本家 Linux の事実、2026-11-12）

出典は手元の参照コピーの `a6xx_gpu.c`、`a6xx.xml`、`a6xx_gmu.c`、`kodiak.dtsi`。行番号は手元の参照コピーのもの。コードは持ち込まない。実装はユーザーが書く。

**1. chip id は読めない** [P]
- A6xx の GPU には、chip id を返すレジスタがない。Linux の `chip_id`（0x06030500）は、カタログと DT の compatible（`qcom,adreno-635.0`）から決まる（`adreno_gpu.c` 1207 行）。
- Linux はこの値の並びを変えて、GMU のファームウェアを起動するときに `GMU_HFI_SFR_ADDR`（0x1F982）へ書く（`a6xx_gmu.c` 1012〜1038 行）。Epinephrine もすでに 0x06035000 を書いている（`epi_gmu.cxx` の `V_GMU_CHIPID`）。
- そこで最初に読む相手は、chip id の代わりに **`RBBM_STATUS`** にする。

**2. GX 側のレジスタの位置** [P]
- GPU のレジスタの窓は `kgsl_3d0_reg_memory` = 0x03D00000、大きさ 0x40000（`kodiak.dtsi` 3218 行）。RBBM はその先頭にある。今の実装が持っている窓は GBIF のページ（+0xF000、CX 側）だけなので、**先頭のページ（0x03D00000〜0x03D00FFF）を新しく map する必要がある。**

| レジスタ | dword | 物理アドレス | 中身 |
|---|---|---|---|
| `RBBM_STATUS` | 0x210 | 0x03D00840 | 各ブロックの BUSY。bit0 = CP_AHB_BUSY_CX_MASTER、bit2 = CP_BUSY、bit23 = GPU_BUSY_IGN_AHB |
| `RBBM_STATUS3` | 0x213 | 0x03D0084C | bit24 = SMMU_STALLED_ON_FAULT |
| `RBBM_INT_0_STATUS` | 0x201 | 0x03D00804 | 割り込みの状態 |
| `RBBM_CLOCK_CNTL` | 0xAE | 0x03D002B8 | ハードウェアのクロックゲーティング |
| `RBBM_GBIF_HALT` / `_ACK` | 0x16 / 0x17 | 0x03D00058 / 0x5C | GX 側の GBIF の halt |

**3. Linux が GX 側に触るタイミング** [P]
- `hw_init`（`a6xx_gpu.c` 1179 行）の最初に OOB GPU_SET を立て、「GMU が GPU を ON のまま保つ」ようにする（1190 行）。ACK が返ったら、待たずにすぐ GX 側に触る。最初に書くのは `GBIF_HALT=0` と `RBBM_GBIF_HALT=0`（1203〜1207 行）で、どちらも書いたあと読み戻している。
- `hw_init` の最後で OOB を解除する（1533 行、「GPU に触り終わったので、電源の管理を始めてよい」）。**GX 側に触ってよいのは、OOB の ACK から解除までの間だけ。**
- `RBBM_STATUS` は、idle の判定（128 行：`RBBM_STATUS & ~bit0` が 0 なら idle）とダンプ（1565 行）で読むだけのレジスタ。読んでも状態は変わらない。

**4. 試験の形（案）**
- 新しい試験用のビット 0x2000 を足す。0x1E80 の 5 ビットをすべて前提にして、全体は `EpiGpuProbe=0x3E80`。
- 読むのは **`RBBM_STATUS` を 1 回だけ**。書き込みはしない。
- 読む場所は、今の `GmuGxOob` の **0x7C3（ACK のクリア、Snap 1）と 0x7C4（OOB の解除）の間**。解除のあとでは読まない。
- 読む直前にもう一度確かめ、どれかが外れていたら読まずに飛ばして記録する：
  - OOB の ACK が成功した
  - GX GDSCR（GPU_CC +0x100C）の bit31 が 1
  - 0x1F8D0 の bit6／bit7 が 0
- 読む直前にブレッドクラム（例：0x7C8）を保存して flush する。読んだ瞬間に電話が固まっても、再起動のあとで `EpiGpuProbeStep` に 0x7C8 が残り、この読み取りが原因だとわかる。
- 記録（例）：`GpuGmuGxReg` = {Attempted、Skipped の理由、そのときの GDSCR、0x1F8D0、`RBBM_STATUS`}。
- 期待する値 [U]：CP も SQE も動かしていないので、0、または bit0（CX 側からの AHB アクセス）だけが立つ値。Linux の idle の判定（bit0 を除いて 0）に合うかを見る。

**5. 危険** [I]
- GX 側のレジスタに CPU から触るのは初めて。GX の GDSC が ON でも、クロックが来ていないとバスが応答せず、電話が固まるか再起動するかもしれない（GPU PDC を読んだときと同じ）。
- 今回わかっていること：OOB のあと GX GDSC は ON で、GPU_CC の PLL0 も動いていた（0xD8000005）。上の 3 つの確認は、残る危険を減らすためのもの。
- `RBBM_CLOCK_CNTL` などほかのレジスタは、`RBBM_STATUS` が無事に読めてから、次の試験で 1 つずつ足す。

### 9.14.1 RBBM_STATUSの単発読み取りの実装（実機未実行）

この節はv48の単発読み取りと20バイト診断の説明。現行の6レジスタ・44バイト形式は§9.14.2を参照。

bit13 `EPI_GMU_PROBE_GX_REG=0x2000` を追加し、`EpiGpuProbe=0x3E80` のときだけ RBBM_STATUS を1回読む。bit13にはbit7/9/10/11/12（0x1E80）をすべて要求し、不足する指定はワンショット解除・flush後、ハードウェアアクセス前に `GpuProbeStatus=6` で拒否する。既存モードのOOB・slumber・後始末は維持する。

読み取りは `GmuGxOob()` のACKクリア・Snap 1（0x7C3）とOOB解除（0x7C4）の間だけで行う。OOB ACK成功、GX GDSCR bit31=1、GX HM（0x1F8D0）のbit6/7=0を確認し、GPU先頭ページ（物理0x03D00000、0x1000バイト）をPAGE_READONLY / non-cacheableで一時mapする。ブレッドクラム0x7C8の保存とflushを確認した後、同じ3条件を再確認してから dword 0x210（物理0x03D00840）を一度だけ読む。OOBのACK判定は保存済みの待ち結果を使う（INFO bit31は既にクリア済み）。ページは解除前にunmapする。

条件不成立・map失敗・ブレッドクラム保存/flush失敗の場合は読まず、理由を記録して必須のOOB解除とslumberへ進む。追加読み取りのスキップ自体は既存のGX試験の結果コードを変えない。0または1との一致を成功条件にする処理も入れず、RBBM_STATUSは生値を記録する。GX側への書き込み、他のRBBM/CPレジスタの読み取り、PDCアクセスは追加しない。

追加診断 `GpuGmuGxReg`（REG_BINARY、little endian、20バイト）は5 DWORD：

`{Attempted, Reason, Gdscr, GxHm, RbbmStatus}`。

Attemptedは実際のREAD_REGISTER_ULONG直前に1とし、読み取りを飛ばした場合は0。Gdscr/GxHmは条件確認時の値で、実際に読む場合はmap・flush後の最終確認値。RbbmStatusと未取得の確認値は0xFFFFFFFF。cleanup/keep両経路で保存し、bit13を指定しない場合は空データ。

| Reason | 内容 |
|---|---|
| 0 | RBBM_STATUSを読み取った（値の内容は判定しない） |
| 1 | 読み取り処理未到達（OOB要求前の失敗、HFI失敗など） |
| 2 | OOB ACKが成功していない |
| 3 | GX GDSCRのbit31が0 |
| 4 | GX HMのbit6またはbit7が1（完全ONではない） |
| 5 | 読み取り専用ページのmap失敗 |
| 6 | 0x7C8の保存またはflush失敗 |

最初のGXアクセスなので、条件を満たしてもクロック等の状態次第ではバスが応答しない可能性が残る [U]。READで停止した場合はOOB解除まで戻らず、再起動後のブレッドクラム0x7C8で位置を特定する。既存の `GpuGmuGx`（340バイト）、Messages（888バイト）、Queues（252バイト）の形式は変更していない。shimにはGPU先頭ページの受け口を追加した。今回、電話の再起動・テスト・ビルド・署名・配置・実機実行は行っていない。

**結果（2026-11-12、v34-akat を起動した直後、Epinephrine v48 / 20.0.2.48、`EpiGpuProbe=0x3E80`）：GX 側のレジスタを初めて読めた** [P]。

| 項目 | 値 |
|---|---|
| `GpuGmuGxReg` | {Attempted 1, Reason 0（読んだ）, GDSCR 0xF8222800, 0x1F8D0 = 0, **`RBBM_STATUS` = 0x00000001**} |
| `GpuGmuStatus` / `GpuGmuKeepCx` / `GpuCxStatus` | 0 / 0 / 0 |
| HFI / idle の判定 / SMMU の Disable / 各復元 | すべて 0 |

- 電話は固まらず、バスも応答した。読んだ時点で GX は ON（GDSCR の bit31 = 1、0x1F8D0 = 0）。
- `RBBM_STATUS` = 0x1：立っているのは bit0（CP_AHB_BUSY_CX_MASTER）だけ。CP も描画のブロックも BUSY ではない。Linux の idle の判定（bit0 を除いて 0）に合う。値は、CPU が CX 側から AHB でこのレジスタを読んでいること自体を示していると見られる [I]。
- そのあとの OOB の解除、slumber、rpmh_stop、後片付けは v47 と同じく、すべて通った。
- 次：同じ ON の間に、読むだけのレジスタを 1 つずつ足す（`RBBM_STATUS3`、`RBBM_INT_0_STATUS`、`RBBM_CLOCK_CNTL` など）。そのあと、Linux の `hw_init` の最初の書き込み（`GBIF_HALT=0`、`RBBM_GBIF_HALT=0`）を調べる。

### 9.14.2 同じOOB中の6レジスタ読み取りへの拡張（実機未実行）

案Aを採用し、bit13の `EpiGpuProbe=0x3E80` の読み取りを6レジスタに広げた。前提の0x1E80、新しい試験ビットを追加しない点、OOB ACK後・解除前だけで読む点、1ページを読み取り専用でmap/unmapする点はv48と同じ。GX側への書き込みは追加しない。

| Valueの添字 | レジスタ | GPU dword | ページ内バイト | ブレッドクラム |
|---|---|---|---|---|
| 0 | RBBM_STATUS | 0x210 | 0x840 | 0x7C8 |
| 1 | RBBM_STATUS3 | 0x213 | 0x84C | 0x7C9 |
| 2 | RBBM_INT_0_STATUS | 0x201 | 0x804 | 0x7CA |
| 3 | RBBM_CLOCK_CNTL | 0x0AE | 0x2B8 | 0x7CB |
| 4 | RBBM_GBIF_HALT | 0x016 | 0x058 | 0x7CC |
| 5 | RBBM_GBIF_HALT_ACK | 0x017 | 0x05C | 0x7CD |

map前にv48の条件（OOB ACK成功、GDSCR bit31=1、GX HM bit6/7=0）を確認する。その後、表の順に各レジスタのブレッドクラムを保存・flushし、条件を再確認して1回だけ読む。読み取りが戻るたびにCountを増やす。確認または保存・flushに失敗した時点で後続を読まず、ページをunmapして必須のOOB解除・slumberへ進む。GBIF側の別ページのHALTをこの読み取り一覧には加えず、INT_CLEAR_CMDにも書かない。

`GpuGmuGxReg`（REG_BINARY、little endian）は11 DWORD＝44バイト：

`{Attempted, Reason, Gdscr, GxHm, Count, Value[6]}`。

Attemptedは最初のREAD直前に1となる。Countは完了した読み取りの数（0〜6）、Valueは上表の順で、未読は0xFFFFFFFF。Reasonはv48と同じ0〜6で、0は全6項目の読み取り完了、途中の失敗はその理由（条件不成立・map失敗・保存失敗）を保持する。途中まで読めた場合はAttempted=1と非0のReasonが共存し、Count件のValueが有効。Gdscr/GxHmは最後に条件確認した値。値が0xFFFFFFFFだったこと自体はエラー条件にせず、生値を保存する。

CPUのMMIO読み取りにはNTSTATUSの戻り値がない。バスが応答しなければ処理自体が戻らず、unmapやOOB解除もできない可能性がある。その場合は0x7C8〜0x7CDのどのブレッドクラムで止まったかを使って対象を特定する。Countの診断は処理が戻ってcleanup/keepに到達した場合に保存される。

机上試験用のshimのGPU先頭ページには、上表の位置に `{1, 0x213, 0x201, 0xAE, 0x16, 0x17}` を設定するfixtureを追加した。ホストテストには、Valueの順序・Count=6・Reason=0・MMIO書き込みなしの確認と、0x7CAの記録保存失敗を注入してCount=2・Reason=6・残り未読で止まる確認を追加した。テストは未実行。版番号の変更・ビルド・署名・配置・実機実行も行っていない。

**机上の試験（2026-11-12）**：`smmu_test` と `gmu_test` はどちらも通った。ただし `gmu_test` は、今回より前からある C4459 の警告（`epi_gmu.cxx` の局所変数 `writes` が `nt_shim.hxx` のグローバル変数と同じ名前）で `build.cmd` のままでは止まる。`/wd4459` を付けて一時的にビルドして確かめた。そのあと shim 側のグローバル変数を `mmioWrites` に変えて直し、`build.cmd` のままで両方の試験が通ることを確かめた（ドライバのコードは変えていない）。

**最初の実行（v48 の実行のあと、再起動しないで、v49 / 20.0.2.49）**：入口で `EPI_GMU_E_PRECOND`（`GpuGmuStatus` 1、NtStatus 0xC0000184）となり、何も触らずに止まった。`GpuGmuRsccEntry` = {0x00010006, 1, 0, 1} で、v48 の rpmh_stop で眠った RSCC が残っていた [P]。KeepCx=0 で終わっていても、GX を ON にする実行（0x1E80／0x3E80）の前には毎回再起動がいる。

**結果（2026-11-12、v34-akat を起動した直後、Epinephrine v49 / 20.0.2.49、`EpiGpuProbe=0x3E80`）：6 個とも読めた** [P]。

| 項目 | 値 |
|---|---|
| `GpuGmuGxReg` | {Attempted 1, Reason 0, GDSCR 0xF8222800, 0x1F8D0 = 0, Count 6} |
| `RBBM_STATUS`（0x210） | 0x00000001 |
| `RBBM_STATUS3`（0x213） | 0x00000000 |
| `RBBM_INT_0_STATUS`（0x201） | 0x00000000 |
| `RBBM_CLOCK_CNTL`（0x0AE） | 0x00000000 |
| `RBBM_GBIF_HALT`（0x016） | 0x00000000 |
| `RBBM_GBIF_HALT_ACK`（0x017） | 0x00000000 |
| `GpuGmuStatus` / `GpuGmuKeepCx` / `GpuCxStatus` | 0 / 0 / 0 |
| `GpuGmuRsccEntry` | {0, 0, 0, 0}（再起動で眠りが解けている） |
| HFI / idle の判定 / GBIF / クロック / SMMU の Disable / 各復元 | すべて 0 |

- `RBBM_STATUS` は v48 と同じ 0x1。`STATUS3` も 0 で、どのブロックも BUSY ではない。
- `INT_0_STATUS` = 0：GX を入れた直後で、残っている割り込みはない。
- `CLOCK_CNTL` = 0：hwcg（ハードウェアのクロックゲーティング）がまだ設定されていない、リセット直後の値と見られる。Linux では `hw_init` の中で hwcg の表を書いてから、この値を設定する [I]。
- `GBIF_HALT` = 0、`HALT_ACK` = 0：RBBM 側の GBIF は止められていない。`hw_init` が最初に書く `RBBM_GBIF_HALT=0` は、今の値と同じになる [I]。
- 6 回の読み取りのあとも、OOB の解除、slumber、rpmh_stop、後片付けはすべて通った。
- 次：Linux の `hw_init` の最初の書き込み（`GBIF_HALT=0`、`RBBM_GBIF_HALT=0` と、そのあとの読み返し）を調べる。

### 9.15 GX 側への最初の書き込みの計画（本家 Linux の事実、2026-11-12）

**Linux の `hw_init` の冒頭**（`a6xx_gpu.c` 1179〜1210）：
1. `a6xx_gmu_set_oob(GMU_OOB_GPU_SET)`（GX を ON に保たせる）。
2. A635 は `a6xx_has_gbif()` が真（偽になるのは A630 だけ）なので、次の 4 つを順に行う。読み返しは値を確かめるためではなく、書き込みを届かせるためのもの。
   - `GBIF_HALT` ← 0、`GBIF_HALT` を読む
   - `RBBM_GBIF_HALT` ← 0、`RBBM_GBIF_HALT` を読む
3. そのあとに `RBBM_SECVID_TSB_CNTL`（0xF803）← 0、TSB の TRUSTED_BASE/SIZE ← 0、各ブロックの `*_ADDR_MODE_CNTL` ← 1、`a6xx_set_hwcg(true)` …と続く。

コメントは「GX domain が collapse されなかった場合に備えて GBIF の halt を外す」。つまり、どちらも 0 になっているのが普通の状態で、2 の書き込みは前回に止めたままの halt を外すためのもの。

**レジスタの場所**（`a6xx.xml`）：

| 名前 | dword | 物理アドレス | 置き場所 |
|---|---|---|---|
| `GBIF_HALT` | 0x3C45 | 0x03D0F114 | GBIF のページ。bit10 の QSB 設定ですでに読み書き可能で割り当てている（`Maps[6]` = 0x03D0F000、dword 0x3C00 から）。GX が OFF でも書けた |
| `GBIF_HALT_ACK` | 0x3C46 | 0x03D0F118 | 同上 |
| `RBBM_GBIF_HALT` | 0x016 | 0x03D00058 | GPU の先頭ページ（GX 側）。v49 の 0 はここ |
| `RBBM_GBIF_HALT_ACK` | 0x017 | 0x03D0005C | 同上。v49 で 0 |

ビットは `GBIF_CLIENT_HALT_MASK` = bit0、`GBIF_ARB_HALT_MASK` = bit1。

**Linux が halt を立てる場所**（`a6xx_bus_clear_pending_transactions`、2085〜2120）：
- 普通の停止（`a6xx_gmu_shutdown` 1455、slumber を通知する前）では `gx_off` = `hung`（普通は偽）。`GBIF_HALT` ← bit0 を書いて ACK の bit0 を待ち、← bit1 を書いて ACK の bit1 を待ち、最後に `GBIF_HALT` ← 0 で外す。`RBBM_GBIF_HALT` には触らない。
- 固まったときと `force_off`（1178）だけ `RBBM_GBIF_HALT` ← 1 を書いて ACK を待ち、0 には戻さない。ここで残った halt を、次の `hw_init` が外す。
- 現行の `GmuGxSlumber()` には、既に0x7D1〜0x7D4でGBIF_HALT=1→ACK bit0待ち→HALT=2→ACK bit1待ち→HALT=0が実装されている。v50でもこの停止手順は維持する。RBBM_GBIF_HALTを立てるforce_offの経路は追加しない。

**提案（v50）**：GX 側に初めて書く。v49 までの読み取りより危険が大きいので、新しいビット（例：bit14、合わせて `0x7E80`、bit13 が前提）に分ける。
- OOB の ACK のあと、v49 の 6 個の読み取りが終わってから、解除の前に行う。
- 先に元の値（`GBIF_HALT`、`GBIF_HALT_ACK`、`RBBM_GBIF_HALT`、`RBBM_GBIF_HALT_ACK`）を読んで記録する。
- Linux と同じ順に、`GBIF_HALT` ← 0 → 読み返し、`RBBM_GBIF_HALT` ← 0 → 読み返し。どちらも書く前に breadcrumb を残し、v48 と同じ GX の確かめをやり直す。
- 元に戻す処理はいらない。0 は普通の状態で、Linux も戻さない。元の値が 0 でなかったときは、その値を診断に残す（halt を外したことになる）。
- 先頭ページは今は読み取り専用で割り当てているので、この段階だけ読み書き可能で割り当てる必要がある。
- 読み返しが 0 でないときは、それ以上書かずに OOB の解除と slumber に進み、診断に残す。その場合に後片付けをどうするかは決めておく必要がある。`RBBM_GBIF_HALT` は GX 側なので、GX が切れれば消えると見られる [I]。`GBIF_HALT` は CX 側（GX が OFF でも書けた）なので、CX を切るまで残る可能性がある [U]。
- 机上の試験：shim の GBIF ページと先頭ページで、書いた 0 が読み返せること、元の値が 0 でないときの記録、途中で breadcrumb が失敗したら書かないこと。

その次の候補は 2 つある。
- slumber の前にバスの halt（`GBIF_HALT` の bit0 → bit1 → 0）を入れて、Linux の普通の停止に合わせる。
- `hw_init` の 3（SECVID と ADDR_MODE）に進む。

### 9.15.1 OOB中のGBIF/RBBM halt解除の実装（実機未実行）

bit14 `EPI_GMU_PROBE_GX_HALT=0x4000` を追加した。前提はbit13とその全前提（0x3E80）で、`EpiGpuProbe=0x7E80` のときだけ実行する。ビット不足はワンショット解除・flush後、ハードウェアアクセス前にstatus 6で拒否する。既存の0x3E80は読み取り専用のまま維持し、0x7E80だけGPU先頭ページをRWでmapする。ページ数や既存の診断ABIは増やさない。

- OOB ACK後、6レジスタの読み取りがCount=6 / Reason=0で終わった場合にだけ進む。先に、CX GBIF_HALT/ACKとRBBM_GBIF_HALT/ACKの4元値を同じOOB中に読む。
- 書く順番はCX GBIF_HALTへ0→同じレジスタを直後に読み返す、次にRBBM_GBIF_HALTへ0→同じレジスタを直後に読み返す。書き込みと読み返しの間にブレッドクラムや状態確認は挟まない。各ACKも記録するが、この時点のACK非0だけでは失敗にしない。
- 元値保存と両書き込みの前に、ブレッドクラム保存・flushとGX確認（OOB ACK成功、GDSCR bit31=1、GX HM bit6/7=0）を行う。途中で確認・保存に失敗したら後続を書かない。HALT本体の読み返しが非0なら後続の追加書き込みを止め、試験失敗として記録する。0を書いた元値を復元する処理は入れない。
- 書き込みや読み返しに異常があっても、既存のOOB解除とslumberを試みる。GX OFFと既存のidle確認に通った後、CX側のGBIF_HALTが0、ACK bit0/1がともに0になることを100 µs間隔・最大10 msで確認する。これは読み取りだけで、追加のリトライ書き込みはしない。解消していればSMMU Disableと通常の復元へ進み、追加試験の失敗は最終status 13に残す。CX側のHALT/ACKが残る、または確認用の記録保存に失敗した場合はstatus 8 / KeepCxとして、クロック・SMMU・資源を保持する。
- RBBM側はOOB解除後に読み直さない。GX OFFの既存安全条件が成立した場合だけ後始末を許し、読み返し異常そのものはstatus 13と生値で残す。GX電源断でHALTが消えることを測定済みとして扱う処理は入れない。GX OFFに戻らない場合は、従来どおりstatus 8 / KeepCx。

追加診断 `GpuGmuGxHalt`（REG_BINARY、little endian、72バイト＝18 DWORD）：

`{Attempted, Reason, Gdscr, GxHm, Count, Status, CxIdleStatus, Before[4], After[4], FinalCx[2], CxPolls}`。

Before/Afterの順序は `{CX HALT, CX ACK, RBBM HALT, RBBM ACK}`。Beforeは4元値、Afterは各HALT書き込み直後のHALT/ACK。Countは完了した書き込み・読み返し組数（0〜2、不一致の組も含む）、Attemptedは最初の書き込み直前に1。Gdscr/GxHmは最後の確認値。未読値と未試行のCxPollsは0xFFFFFFFF。Statusは追加試験、CxIdleStatusは後片付け中のCX HALT/ACK確認のNTSTATUSで、未試行はSTATUS_NOT_FOUND。FinalCxはその最終HALT/ACK、CxPollsは100 µs待ちの回数（0〜100）。cleanup/keepの両経路で保存し、他モードでは空データ。

Reasonは0=2組完了、1=未到達、2=OOB ACK失敗、3=GDSCR OFF、4=GX HMが完全ONでない、5=map失敗、6=ブレッドクラム失敗、7=HALT読み返し非0、8=前提の6読み取り未完了。前提の読み取り段階で止まった場合はそのReasonを引き継ぎ、StatusをSTATUS_INVALID_DEVICE_STATEとする。成功済みでも後片付けでKeepCxになることがあるため、CxIdleStatusと既存のGpuGmuStatus/KeepCxを併読する。

| ブレッドクラム | 内容 |
|---|---|
| 0x7C8〜0x7CD | 既存の6レジスタ読み取り |
| 0x7CE | 4元値保存前のflush・GX確認 |
| 0x7D6 | CX GBIF_HALT=0の前のflush・GX確認と即時読み返し |
| 0x7D7 | RBBM_GBIF_HALT=0の前のflush・GX確認と即時読み返し |
| 0x7D8 | reset/rpmh_stop・既存idle確認後のCX HALT/ACK待ち |

実行順は0x7CD→0x7CE→0x7D6→0x7D7→既存の0x7C4（OOB解除）で、後片付けの0x7D8は既存のidle確認後。0x7D0〜0x7D5のslumber処理と番号は変えていない。追加のGX書き込みはRBBM_GBIF_HALT=0だけで、SECVID・ADDR_MODE・hwcg、force_off、PDCには進まない。

shimにはRW/RO写像の確認、両haltのclear応答、片側のclearが効かない状態の注入を追加した。ホスト試験には2組成功、CX側不一致でRBBMへ書かず停止・最終CX確認も失敗、RBBM側だけ不一致でもCX側は解消しているケースを追加した。試験・版番号変更・ビルド・署名・配置・実機実行は行っていない。

**最初の実行（2026-11-12、再起動の直後、v50 / 20.0.2.50、`EpiGpuProbe=0x7E80`）**：halt の解除そのものは成功した（Reason 0、Count 2、Status 0）。ただし最後の確かめで止まり、`GpuGmuStatus` 8、`KeepCx` 1 になった [P]。
- Before = After = {CX HALT 0, **CX ACK 3**, RBBM HALT 0, RBBM ACK 0}。どの HALT も元から 0 で、書き込みで何も変わっていない。
- `GBIF_HALT_ACK` は、何も書く前から 3 だった。halt が立っていなくても bit0/1 が立っているのが普通の状態である [P]。Linux は halt を立てたあと ACK のビットが立つのを待つだけで、0 に戻るのは待たないので、Linux の手順とも矛盾しない [I]。
- 最後の確かめが「ACK の bit0/1 = 0」を求めていたため、100 回（10 ms）見ても FinalCx = {0, 3} のままで `STATUS_IO_TIMEOUT`（0xC00000B5）になった。halt が残っていたわけではない。
- 修正（v51）：最後の確かめは `GBIF_HALT == 0` だけを見る。ACK は記録するだけにする。HALT が残ったときに KeepCx にする動きは残す。机上の試験に、HALT=0 で ACK=3 のまま成功するケースを足した。

**結果（2026-11-12、再起動の直後、v51 / 20.0.2.51、`EpiGpuProbe=0x7E80`）：GX 側への初めての書き込みが成功し、後片付けまで通った** [P]。

| 項目 | 値 |
|---|---|
| `GpuGmuGxReg` | {1, 0, 0xF8222800, 0, Count 6}、値は v49 と同じ {1, 0, 0, 0, 0, 0} |
| `GpuGmuGxHalt` | Attempted 1、Reason 0、GDSCR 0xF8222800、GX HM 0、Count 2、Status 0、CxIdleStatus 0 |
| Before / After | {0, 3, 0, 0} / {0, 3, 0, 0} |
| FinalCx / CxPolls | {0, 3} / 0（最初の 1 回で確認できた） |
| `GpuGmuStatus` / `GpuGmuKeepCx` / `GpuCxStatus` | 0 / 0 / 0 |
| HFI / idle の判定 / GBIF / クロック / SMMU の Disable / RSCC と各復元 | すべて 0 |

- `GBIF_HALT=0`（CX 側）と `RBBM_GBIF_HALT=0`（GX 側）を書いて、電話も固まらず、読み返しも 0 だった。GX 側のレジスタに書けることを初めて確かめた。
- どちらの HALT も元から 0 だったので、ハードウェアの状態は変わっていない。`hw_init` の最初の手順を、Linux と同じ順に実行できたということになる。
- 次：`hw_init` の 3（`RBBM_SECVID_TSB_CNTL`、TSB の TRUSTED_BASE/SIZE、`*_ADDR_MODE_CNTL`）に進む。slumber の前のバスの halt は、v43 からもう入っている（§9.15 の訂正を参照）。

### 9.16 hw_init の次の書き込み（SECVID と ADDR_MODE）の計画（本家 Linux の事実、2026-11-12）

**Linux の順番**（`a6xx_gpu.c` 1210〜1237、GBIF の halt を外した直後）：
1. `RBBM_SECVID_TSB_CNTL` ← 0
2. （A619 holi だけ sptprac。A635 には関係ない）
3. `RBBM_SECVID_TSB_TRUSTED_BASE`（64 ビット、`gpu_write64` なので下位 → 上位の順）← 0、`RBBM_SECVID_TSB_TRUSTED_SIZE` ← 0。コメントは「安全なメモリの範囲を無効にする。使わないし、仮想アドレス空間の一部をふさぎたくない」
4. A7xx でなければ（A635 は A6xx なので当てはまる）、12 個の `*_ADDR_MODE_CNTL` ← 1（全ブロックで 64 ビットのアドレスを使う）
5. そのあとに `a6xx_set_hwcg(true)` が続く（今回の範囲外）

`RBBM_SECVID_TRUST_CNTL`（0xF400）は、もっとあとで zap シェーダーがないときだけ書かれるもので、TZ に守られている可能性がある。今回の範囲には入れない。

**レジスタの場所**（`a6xx.xml`。物理アドレス = 0x03D00000 + dword × 4）：

| 段 | 名前 | dword | 窓の中のバイト | ページ | Linux が書く値 |
|---|---|---|---|---|---|
| A | `RBBM_SECVID_TSB_CNTL` | 0xF803 | 0x3E00C | 0x3E000 | 0 |
| A | `RBBM_SECVID_TSB_TRUSTED_BASE` 下位 / 上位 | 0xF800 / 0xF801 | 0x3E000 / 0x3E004 | 0x3E000 | 0 / 0 |
| A | `RBBM_SECVID_TSB_TRUSTED_SIZE` | 0xF802 | 0x3E008 | 0x3E000 | 0 |
| B | `CP_ADDR_MODE_CNTL` | 0x0842 | 0x02108 | 0x02000 | 1 |
| B | `VSC_ADDR_MODE_CNTL` | 0x0C01 | 0x03004 | 0x03000 | 1 |
| B | `GRAS_ADDR_MODE_CNTL` | 0x8601 | 0x21804 | 0x21000 | 1 |
| B | `RB_ADDR_MODE_CNTL` | 0x8E05 | 0x23814 | 0x23000 | 1 |
| B | `PC_ADDR_MODE_CNTL` | 0x9E01 | 0x27804 | 0x27000 | 1 |
| B | `HLSQ_ADDR_MODE_CNTL` | 0xBE05 | 0x2F814 | 0x2F000 | 1 |
| B | `VFD_ADDR_MODE_CNTL` | 0xA601 | 0x29804 | 0x29000 | 1 |
| B | `VPC_ADDR_MODE_CNTL` | 0x9601 | 0x25804 | 0x25000 | 1 |
| B | `UCHE_ADDR_MODE_CNTL` | 0x0E00 | 0x03800 | 0x03000 | 1 |
| B | `SP_ADDR_MODE_CNTL` | 0xAE01 | 0x2B804 | 0x2B000 | 1 |
| B | `TPL1_ADDR_MODE_CNTL` | 0xB601 | 0x2D804 | 0x2D000 | 1 |
| B | `RBBM_SECVID_TSB_ADDR_MODE_CNTL` | 0xF810 | 0x3E040 | 0x3E000 | 1 |

B の行は Linux が書く順に並べてある。`ADDR_MODE_CNTL` は `a5xx_address_mode` 型で、bit0 が 64 ビットの指定。

**ページの割り当て**：
- 使うページは 11 枚（0x02000、0x03000、0x21000、0x23000、0x25000、0x27000、0x29000、0x2B000、0x2D000、0x2F000、0x3E000）で、すべて GPU のレジスタ窓（0x03D00000、0x40000 バイト）の中にある。
- 次のどちらかを選べる。
  1. 窓全体（0x40000 バイト）を一度に、読み書き可能で割り当てる。Linux と同じ形で、手順が簡単になる。割り当てるだけではハードウェアに触らない。
  2. 使うページだけを 1 枚ずつ割り当てる。触れる範囲が一番狭くなる。
- 窓の中には GPU PDC（0x0B290000）は含まれない。

**値の記録と読み返し**：
- 書く前に、その段のレジスタの元の値をすべて読んで記録する。
- 1 つずつ、breadcrumb と GX の確かめ（v48 と同じ）→ 書く → すぐ読み返す。
- 読み返しが書いた値と違っても、その段のそれ以降は書かないで止め、OOB の解除と slumber に進む。
- B の `GRAS`〜`TPL1` などは、描画の設定（context）のレジスタになる。CPU から読み返したときに書いた値が見えるかどうかは確かめていない [U]。最初は、読み返しが違うことだけを理由にした失敗にはせず、値を記録するだけにする案もある。
- **元に戻す処理はいらない**と見ている。どれも GX 側の設定で、GX を切ると消える [I]。Linux も戻していない。次の実行の最初に読む元の値で確かめられる（毎回再起動するので、リセット直後の値になる）。

**段に分けて試す**：
- **段 A（SECVID の 4 つ、1 ページ）**：新しいビット（例：bit15、合わせて `0xFE80`、bit14 が前提）。halt を外したあと、OOB を解除する前に行う。
- **段 B（ADDR_MODE の 12 個、11 ページ）**：さらに新しいビット（例：bit16、合わせて `0x1FE80`、bit15 が前提）。段 A のあとに続けて行う。
- 段 A だけで 1 回実機で試し、通ってから段 B を足す。

**診断**（案）：
- `GpuGmuGxInit`：`{Attempted, Reason, Gdscr, GxHm, Count, Status, Before[16], After[16]}`。並び順は上の表と同じ（A の 4 つ → B の 12 個）。
- まだ読んでいない値は 0xFFFFFFFF。Reason は v48 の 0〜6 と、7 = 読み返しが違う、8 = 前の段が終わっていない。

**机上の試験**：
- shim の 0x03D00000 からの 0x40000 バイト（または 11 ページ）に受け口を作る。
- 試すこと：
  - 書いた値が上の順で読み返せること
  - 途中で breadcrumb が失敗したら、それ以降を書かないこと
  - 段 A だけのときは、段 B のページに何も書かないこと
  - 読み返しが違うときに止まること

### 9.16.1 段Aの実装（実機未実行）

`EPI_GMU_PROBE_SECVID=0x8000` を追加。bit14と全前提が必要で、`0xFE80` で段Aだけを実行する。bit16は今回は予約扱いとし、指定時はワンショット解除・flush後にstatus 6で拒否する。段Bは段Aの実機確認後に追加する。

既存の6読み取りと2組のhalt解除が成功したあと、同じOOBの解除前に、物理0x03D3E000の1ページだけをRW・非キャッシュでmapする。元値を4個すべて記録してから、TSB_CNTL、TRUSTED_BASE下位、上位、TRUSTED_SIZEの順に0を書き、各書き込み直後に読み返す。元値の各読み取り前（0x800〜0x803）と各書き込み前（0x810〜0x813）にbreadcrumbを保存・flushし、OOB ACK成功・GDSCR bit31・GX HM bit6/7を再確認する。

確認・breadcrumb・mapの失敗、または読み戻し不一致で後続の書き込みを止め、mapを解除してOOB解除と既存のslumberへ進む。元値の復元は行わない。安全な後片付けが成功すれば試験失敗はstatus 13、既存のGX OFF・idle・CX HALT確認や後片付けが失敗すればstatus 8 / KeepCx。CX ACKは記録だけで、0を要求しない。

`GpuGmuGxInit` はREG_BINARY・152バイト（38 DWORD）：`{Attempted, Reason, Gdscr, GxHm, Count, Status, Before[16], After[16]}`。cleanup/keepの両経路で保存する。Before/Afterの先頭4個は段Aの上記順序、残り12個は予約で0xFFFFFFFF。未読値は0xFFFFFFFF、未試行StatusはSTATUS_NOT_FOUND。Countは完了した書き込み・読み返し数（不一致も含む0〜4）、Attemptedは最初の書き込み直前に1。Reasonは0=完了、1=未到達、2=OOB ACK失敗、3=GDSCR OFF、4=GX HM不成立、5=map失敗、6=breadcrumb失敗、7=読み戻し不一致、8=前提のhalt解除未完了。Statusは段AのNTSTATUS。

shimとホスト試験に、書き込み順と全元値の保存、予約スロット未読、元値読み取り中・書き込み途中のbreadcrumb失敗、読み戻し不一致での停止を追加。試験・ビルド・配置・実機実行は未実施。TRUST_CNTL、ADDR_MODE、hwcgには触れない。

**結果（2026-11-12、v34-akat を起動した直後、Epinephrine v52 / 20.0.2.52、`EpiGpuProbe=0xFE80`）：段 A が成功し、後片付けまで通った** [P]。

| 項目 | 値 |
|---|---|
| `GpuGmuGxInit` | Attempted 1、Reason 0、GDSCR 0xF8222800、GX HM 0、Count 4、Status 0 |
| Before[0..3]（TSB_CNTL、TRUSTED_BASE 下位、上位、TRUSTED_SIZE） | 0、0、0、0 |
| After[0..3] | 0、0、0、0 |
| Before/After[4..15] | 0xFFFFFFFF（段 B は予約のまま） |
| `GpuGmuGxReg` / `GpuGmuGxHalt` | v51 と同じ（Count 6 / Count 2、Before = After = {0, 3, 0, 0}） |
| `GpuGmuStatus` / `GpuGmuKeepCx` / `GpuCxStatus` | 0 / 0 / 0 |
| HFI / idle の判定 / GBIF / クロック / SMMU の Disable / RSCC と各復元 | すべて 0 |

- SECVID の 4 つのレジスタに書いても、TZ に止められることはなく、電話も固まらなかった。
- 4 つとも元から 0 だったので、halt のときと同じく、ハードウェアの状態は変わっていない。書き込みが本当に効いているかどうかは、この結果からは区別できない [I]。
- 段 B（`*_ADDR_MODE_CNTL` ← 1）では、リセット直後の値（0 と見られる）とは違う値を書くことになる。書いた値が読み返せるかどうかで、GX 側への書き込みが効くことを初めて確かめられる。

### 9.16.2 段Bの実装（実機未実行）

v52での段A成功を受け、bit16 `EPI_GMU_PROBE_ADDR_MODE=0x10000` の拒否を解除した。bit15とその全前提が必要で、`EpiGpuProbe=0x1FE80` のとき、段Aが成功したあと、同じOOBを解除する前に段Bを実行する。前提不足はワンショット解除・flush後にstatus 6で拒否する。`0xFE80` までの処理は変更していない。

段Bでは§9.16の11ページだけをRW・非キャッシュでmapする。VSCとUCHEのページは共有する。12個すべての元値を記録してから、CP、VSC、GRAS、RB、PC、HLSQ、VFD、VPC、UCHE、SP、TPL1、SECVID TSBの順に1を書き、各書き込み直後に同じレジスタを読み返す。元値の各読み取り前に0x820〜0x82B、各書き込み前に0x830〜0x83Bのbreadcrumbを保存・flushし、OOB ACK成功、GDSCR bit31=1、GX HM bit6/7=0を再確認する。

最初の試験では読み返しも厳密に1と比較する方を採用した。不一致・breadcrumb・GX確認の失敗でそれ以降の段B書き込みを止める。map失敗なら段Bは書かない。取得済みのmapはすべて解除し、OOB解除・slumberと既存の後片付けへ進む。元値の復元は行わない。安全な後片付けが成功すればstatus 13、既存の安全確認や復元が失敗すればstatus 8 / KeepCxという扱いは段Aと同じ。TRUST_CNTL、hwcg、CP実行、GPU PDCには進まない。

`GpuGmuGxInit` の形式は152バイトのまま。Before/After[0..3]は段A、[4..15]は段Bの上記順序。Countは両段を通した完了済み書き込み・読み返し数（不一致を含む最大16）で、段Bの元値記録やmapで失敗した場合は4のまま。未読値は0xFFFFFFFF。Status/Reasonは最後に実行した段の結果で、段Bの不一致もReason 7となる。段A失敗時は段Bを呼ばず、段Aの結果を保持する。

shimに段Bのページと書き込みの記録、map失敗・書き込み無視の注入を追加。ホスト試験には、12個の順序と全元値の保存、段Aだけなら段Bを書かないこと、段A未完了時の拒否、各書き込み前のbreadcrumb失敗、元値記録中・mapの失敗、各項目の読み戻し不一致による停止を追加した。試験・ビルド・配置・実機実行は未実施。次にGXをONにする実機試験の前には、ユーザー側で再起動する。

**結果（2026-11-12、v34-akat を起動した直後、Epinephrine v53 / 20.0.2.53、`EpiGpuProbe=0x1FE80`）：段 B が成功した。GX 側に書いた値が読み返せることを初めて確かめた** [P]。

| 項目 | 値 |
|---|---|
| `GpuGmuGxInit` | Attempted 1、Reason 0、GDSCR 0xF8222800、GX HM 0、Count 16、Status 0 |
| Before[0..3] → After[0..3]（段 A） | 0 → 0（v52 と同じ） |
| Before[4..15] → After[4..15]（段 B：CP、VSC、GRAS、RB、PC、HLSQ、VFD、VPC、UCHE、SP、TPL1、SECVID_TSB） | **すべて 0 → 1** |
| `GpuGmuGxReg` / `GpuGmuGxHalt` | v51 と同じ |
| `GpuGmuStatus` / `GpuGmuKeepCx` / `GpuCxStatus` | 0 / 0 / 0 |
| HFI / idle の判定 / GBIF / クロック / SMMU の Disable / RSCC と各復元 | すべて 0 |

- 12 個とも、リセット直後の値は 0 だった（32 ビットのアドレス）。1 を書くと、すぐに 1 が読み返せた。
- 描画の設定（context）のレジスタ（GRAS、RB、PC、HLSQ、VFD、VPC、SP、TPL1）も、CPU から書いた値がそのまま読み返せた。§9.16 で [U] としていた点は、ADDR_MODE については解決した。
- 元に戻していないが、後片付け（slumber、rpmh_stop、CX OFF）はすべて通った。次の実行の最初に読む元の値が 0 に戻っていれば、GX を切ると設定が消えることも確かめられる（毎回再起動するので、その確認は再起動のあとになる）。
- これで `hw_init` の冒頭（OOB → GBIF の halt の解除 → SECVID → ADDR_MODE）を、Linux と同じ順に実行できた。次は `a6xx_set_hwcg(gpu, true)`（クロックゲーティングの表）になる。

### 9.17 hwcg（ハードウェアのクロックゲーティング）の計画（本家 Linux の事実、2026-11-12）

`hw_init` では ADDR_MODE の直後に `a6xx_set_hwcg(gpu, true)` を呼ぶ（`a6xx_gpu.c` 1240）。中身は `a6xx_gpu.c` 641〜721。

**A635 で使う値**（`a6xx_catalog.c` 1124〜1137、chip_ids 0x06030500）：
- `.hwcg = a660_hwcg`（コメントにも「a635 と a660 用」とある）、`.gmu_cgc_mode = 0x00020202`
- A630・A610・A612・A702・A615 の系列・A7xx のどれでもないので、`clock_cntl_on = 0x8AA8AA82`、`cgc_delay = 0x10111`、`cgc_hyst = 0x5555`
- A610 の系列でも A7xx でもないので、SP のクロックを止めてから表を書く手順が入る

**Linux の順番**（`state = true` のとき）：
1. GMU 側の 3 つ（`gmu_write`）：
   - `GPU_GMU_AO_GMU_CGC_MODE_CNTL`（dword 0x23B09）← 0x00020202
   - `GPU_GMU_AO_GMU_CGC_DELAY_CNTL`（0x23B0A）← 0x00010111
   - `GPU_GMU_AO_GMU_CGC_HYST_CNTL`（0x23B0B）← 0x00005555
2. `RBBM_CLOCK_CNTL`（0x0AE）を読む。もう 0x8AA8AA82 なら、ここで終わる（v49 で読んだ値は 0 なので、先へ進む）。
3. `GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL`（dword 0x1A880）の bit0 を 0 にする（`gmu_rmw(…, 1, 0)`、SP のクロックを止める）。
4. 下の表の 49 個を、表の順に書く。
5. 同じレジスタの bit0 を 1 に戻す（`gmu_rmw(…, 0, 1)`、SP のクロックを戻す）。
6. `RBBM_CLOCK_CNTL` ← 0x8AA8AA82。

**レジスタの場所**：
- dword 0x23B09〜0x23B0B は GMU のページ B（0x03D8E000、dword 0x23800〜0x23BFF）にある。このページはもう割り当ててある。
- dword 0x1A880 は物理アドレス 0x03D6A200（ページ 0x03D6A000）。**今は割り当てていない新しいページ**。隣の 0x1A881 は `GMU_GX_SPTPRAC_POWER_CONTROL`。
- 表の 48 個と `RBBM_CLOCK_CNTL` は GPU の先頭ページ（0x03D00000）。v48 から割り当てているページと同じ。
- `RBBM_ISDB_CNT`（0x533）だけはページ 0x03D01000（ページ内 0x4CC）。

**表 `a660_hwcg`**（順番どおり。dword ← 値）：

| # | 名前 | dword | 値 |
|---|---|---|---|
| 0 | CLOCK_CNTL_SP0 | 0x0B0 | 0x02222222 |
| 1 | CLOCK_CNTL2_SP0 | 0x0B4 | 0x02222220 |
| 2 | CLOCK_DELAY_SP0 | 0x0B8 | 0x00000080 |
| 3 | CLOCK_HYST_SP0 | 0x0BC | 0x0000F3CF |
| 4 | CLOCK_CNTL_TP0 | 0x0C0 | 0x22222222 |
| 5 | CLOCK_CNTL2_TP0 | 0x0C4 | 0x22222222 |
| 6 | CLOCK_CNTL3_TP0 | 0x0C8 | 0x22222222 |
| 7 | CLOCK_CNTL4_TP0 | 0x0CC | 0x00022222 |
| 8 | CLOCK_DELAY_TP0 | 0x0D0 | 0x11111111 |
| 9 | CLOCK_DELAY2_TP0 | 0x0D4 | 0x11111111 |
| 10 | CLOCK_DELAY3_TP0 | 0x0D8 | 0x11111111 |
| 11 | CLOCK_DELAY4_TP0 | 0x0DC | 0x00011111 |
| 12 | CLOCK_HYST_TP0 | 0x0E0 | 0x77777777 |
| 13 | CLOCK_HYST2_TP0 | 0x0E4 | 0x77777777 |
| 14 | CLOCK_HYST3_TP0 | 0x0E8 | 0x77777777 |
| 15 | CLOCK_HYST4_TP0 | 0x0EC | 0x00077777 |
| 16 | CLOCK_CNTL_RB0 | 0x0F0 | 0x22222222 |
| 17 | CLOCK_CNTL2_RB0 | 0x0F4 | 0x01002222 |
| 18 | CLOCK_CNTL_CCU0 | 0x0F8 | 0x00002220 |
| 19 | CLOCK_HYST_RB_CCU0 | 0x100 | 0x00040F00 |
| 20 | CLOCK_CNTL_RAC | 0x104 | 0x25222022 |
| 21 | CLOCK_CNTL2_RAC | 0x105 | 0x00005555 |
| 22 | CLOCK_DELAY_RAC | 0x106 | 0x00000011 |
| 23 | CLOCK_HYST_RAC | 0x107 | 0x00445044 |
| 24 | CLOCK_CNTL_TSE_RAS_RBBM | 0x108 | 0x04222222 |
| 25 | CLOCK_MODE_VFD | 0x111 | 0x00002222 |
| 26 | CLOCK_MODE_GPC | 0x114 | 0x00222222 |
| 27 | CLOCK_DELAY_HLSQ_2 | 0x117 | 0x00000002 |
| 28 | CLOCK_MODE_HLSQ | 0x11B | 0x00002222 |
| 29 | CLOCK_DELAY_TSE_RAS_RBBM | 0x109 | 0x00004000 |
| 30 | CLOCK_DELAY_VFD | 0x112 | 0x00002222 |
| 31 | CLOCK_DELAY_GPC | 0x115 | 0x00000200 |
| 32 | CLOCK_DELAY_HLSQ | 0x11C | 0x00000000 |
| 33 | CLOCK_HYST_TSE_RAS_RBBM | 0x10A | 0x00000000 |
| 34 | CLOCK_HYST_VFD | 0x113 | 0x00000000 |
| 35 | CLOCK_HYST_GPC | 0x116 | 0x04104004 |
| 36 | CLOCK_HYST_HLSQ | 0x11D | 0x00000000 |
| 37 | CLOCK_CNTL_TEX_FCHE | 0x120 | 0x00000222 |
| 38 | CLOCK_DELAY_TEX_FCHE | 0x121 | 0x00000111 |
| 39 | CLOCK_HYST_TEX_FCHE | 0x122 | 0x00000000 |
| 40 | CLOCK_CNTL_UCHE | 0x10B | 0x22222222 |
| 41 | CLOCK_HYST_UCHE | 0x110 | 0x00000004 |
| 42 | CLOCK_DELAY_UCHE | 0x10F | 0x00000002 |
| 43 | ISDB_CNT | 0x533 | 0x00000182 |
| 44 | RAC_THRESHOLD_CNT | 0x044 | 0x00000000 |
| 45 | SP_HYST_CNT | 0x042 | 0x00000000 |
| 46 | CLOCK_CNTL_GMU_GX | 0x118 | 0x00000222 |
| 47 | CLOCK_DELAY_GMU_GX | 0x119 | 0x00000111 |
| 48 | CLOCK_HYST_GMU_GX | 0x11A | 0x00000555 |

名前の頭の `RBBM_` は省いた。dword は `a6xx.xml` で A6XX の変種に当たるもの。

**提案（段 C、例：bit17、合わせて `0x3FE80`、bit16 が前提）**：段 B のあと、OOB を解除する前に行う。
- 書く前に、次の元の値を全部読んで記録する：GMU の CGC の 3 つ、`RBBM_CLOCK_CNTL`、`SPTPRAC_CLOCK_CONTROL`、表の 49 個。
- `RBBM_CLOCK_CNTL` がもう 0x8AA8AA82 なら、Linux と同じく何も書かない（記録だけ）。
- 書く順番は Linux と同じ 1 → 3 → 4 → 5 → 6。どの書き込みの前にも breadcrumb と GX の確かめをし、書いたらすぐ読み返す。
- **3 で SP のクロックを止めたあとに途中で止まった場合も、必ず 5（bit0 を 1 に戻す）を行ってから** OOB の解除と slumber に進む。止める理由は、breadcrumb の失敗、GX の確かめの失敗、読み返しの違いのどれでも同じ。
- 読み返しが違ったら、表のそれ以降と 6 は書かない。表の中には予約ビットがあって、書いた値どおりに読めないものがあるかもしれない [U]。最初の実行では、違ったところで止めて、その値を見る。
- **元に戻す処理**：
  - GPU 側（表と `RBBM_CLOCK_CNTL`）と `SPTPRAC_CLOCK_CONTROL` は GX 側なので、GX を切ると消える [I]。Linux も戻していない。
  - GMU の CGC の 3 つは `GPU_GMU_AO`（常時 ON の領域）にあり、GX を切っても残る可能性が高い [I]。後片付けで元の値に戻すのがよい（bit10 の GBIF QSB と同じ扱い）。戻せなかったら `KeepCx` にする。
- **ページ**：0x03D6A000 を新しく読み書き可能で割り当てる。GPU のページは、先頭（0x03D00000）と 0x03D01000 の 2 枚。

**診断**（案）：`GpuGmuGxHwcg` = `{Attempted, Reason, Gdscr, GxHm, Count, Status, Skipped, CgcBefore[3], CgcAfter[3], ClockCntlBefore, ClockCntlAfter, SptpracBefore, SptpracAfterClear, SptpracAfterSet, Before[49], After[49], CgcRestored[3], CgcRestoreStatus}`。
- Count は書いて読み返した数（CGC の 3 個 + 表の 49 個 + `RBBM_CLOCK_CNTL` の最大 53。SPTPRAC の 2 回は別に記録する）。
- Reason は v48 の 0〜6 に、7 = 読み返しが違う、8 = 前の段が終わっていない、9 = SP のクロックを戻せなかった、を足す。
- 9 のときは、GX が切れるまで SP のクロックが止まったままになるだけなので、後片付けは続ける [I]。

**机上の試験**：
- shim に、GMU のページ 0x03D6A000、GPU の 0x03D01000 の受け口と、SPTPRAC の bit0 の書き込みの記録を足す。
- 試すこと：
  - 53 個の書き込みの順番と値
  - `RBBM_CLOCK_CNTL` = 0x8AA8AA82 のとき何も書かないこと
  - 表の途中で止まっても SPTPRAC の bit0 が 1 に戻ること
  - CGC の 3 つが後片付けで元の値に戻ること

### 9.17.1 段C（hwcg）の実装（実機未実行）

bit17 `EPI_GMU_PROBE_HWCG=0x20000` を追加した。bit16とその全前提が必要で、`0x3FE80` で段B成功後、同じOOBの解除前に実行する。前提不足はワンショット解除・flush後にstatus 6で拒否する。既存の`0x1FE80`までの設定手順は変更していない。

§9.17の提案に合わせ、まずCGC 3個、CLOCK_CNTL、SPTPRAC、表49個の全元値を保存する。CLOCK_CNTLが既に0x8AA8AA82ならSkipped=1としてCGCを含む書き込みを省略する。それ以外はCGC 3個→SPTPRAC bit0クリア→表49個→SPTPRAC bit0セット→CLOCK_CNTLの順とし、各書き込み直後に読み返し、全ビット一致を求める。元値保存中と通常書き込み前には、breadcrumb保存・flushとGX確認を行う。mapはGPU先頭、GPU+0x1000、GPU+0x6A000の3ページだけで、全経路で解除する。

SPTPRACのクリアを試みたあとは、どのエラーでも必須のbit0セット処理を通ってからOOB解除・slumberへ進む。復帰用breadcrumb/確認が失敗した場合も、この復帰書き込みは省略しない。SPTPRACはその時点の値を読み、bit0だけ変更して書く。復帰読み戻しが一致しなければReason 9、それ以外の途中エラーでは元のReasonを保持する。異常があった場合は残りの表と最後のCLOCK_CNTLを書かない。GX側の元値復元はしない。

CGCは実際に書いた個数（Countの先頭最大3個）を、既存のreset/idle確認とSMMU Disableが成功したあと、クロック復元の前に元へ戻す。各項目のbreadcrumbが失敗しても復元書き込み自体は行い、3個すべての復元を試みる。読み戻しまたは記録保存に失敗した場合はstatus 8 / KeepCxとする。既存の安全確認やSMMU Disableで先にKeepCxとなった場合は、CGCもその時点の状態を保持する。hwcg設定だけの失敗で安全な後片付けが成功すればstatus 13。

`GpuGmuGxHwcg` はREG_BINARY・480バイト（120 DWORD）で、§9.17の提案どおり `{Attempted, Reason, Gdscr, GxHm, Count, Status, Skipped, CgcBefore[3], CgcAfter[3], ClockCntlBefore, ClockCntlAfter, SptpracBefore, SptpracAfterClear, SptpracAfterSet, Before[49], After[49], CgcRestored[3], CgcRestoreStatus}`。CGCの順序はMODE、DELAY、HYST。CountはCGC・表・CLOCK_CNTLの読み戻し完了数（不一致も含む最大53）で、SPTPRACの2回は含めない。Attemptedは最初のCGC書き込み直前に1、Skippedは既設定時だけ1。Status/CgcRestoreStatusはNTSTATUS、未試行はSTATUS_NOT_FOUND、未読値は0xFFFFFFFF。Reasonは0〜8が従来と同じ、9はSPクロック復帰失敗。cleanup/keepの両経路とCGC復元直後に保存する。

| breadcrumb | 内容 |
|---|---|
| 0x840〜0x875 | 全54個の元値保存前のflush・GX確認（0x840はmap前にも使用） |
| 0x880〜0x882 | CGC 3個の設定 |
| 0x883 | SPTPRAC bit0クリア |
| 0x890〜0x8C0 | 表49個の設定 |
| 0x8C1 | 必須のSPTPRAC bit0セット |
| 0x8C2 | CLOCK_CNTL設定 |
| 0x8D0〜0x8D2 | CGC元値復元 |

shimに2ページの受け口、SPTPRACとhwcgの書き込み記録、書き込み無視の注入を追加。ホスト試験に全55書き込み（SPTPRACを含む）の順序と値、既設定時の省略、各表項目のbreadcrumb失敗後のSP復帰、読み戻し不一致、復帰breadcrumb失敗、SP復帰失敗、元値保存中の停止、CGC復元と復元失敗を追加した。表49組のレジスタと値は§9.17との機械的照合で一致を確認した。試験・ビルド・署名・配置・実機実行は未実施。

#### 9.17.2 結果（v54）

**結果（2026-11-12、v34-akat、Epinephrine v54 / 20.0.2.54、`EpiGpuProbe=0x3FE80`、23:25 の再起動後）：途中で停止したが、安全に後片付けまで通った** [P]。

- 全体：
  - `GpuGmuStatus=13`（E_GX）、NtStatus 0xC0000185。
  - KeepCx 0。teardown、slumber、CX の後片付けはすべて 0。
  - CGC の復元は 0／0／0 に戻り、`CgcRestoreStatus=0`。
  - 機器が止まることはなく、WinRM も生きていた。
- `GpuGmuGxHwcg`（480 B）：
  - Attempted 1、Reason 9、Gdscr 0xF8222800、GxHm 0、Count 23、Skipped 0。
  - CGC：元値は 0／0／0、書き込み後は 0x00020202／0x00010111／0x00005555（一致）。
  - `RBBM_CLOCK_CNTL` の元値は 0。最後の書き込みには進んでいない（After は 0xFFFFFFFF）。
  - **SPTPRAC_CLOCK_CONTROL（0x03D6A200）は、元値、bit0 クリア後、bit0 セット後のどれも 0**。
  - 表の元値 49 個はすべて 0。
  - 表 #0〜#18 は書いた値と一致した。
  - **表 #19 `CLOCK_HYST_RB_CCU0`（dword 0x100）は 0x00040F00 を書いて 0x00000F00 が返った**。bit18 だけが落ちた。#20 以降は書いていない。
- Count 23 の内訳は、CGC 3 個と表 #0〜#19 の 20 個。
- 停止の順番：
  1. 表 #19 の不一致で Reason 7 になる。
  2. 必須の SP 復帰に進む。
  3. SPTPRAC は bit0 をセットしても 0 のままなので、Reason が 9 に上書きされた。
  - 最初の原因は #19 で、Reason 9 は 2 番目の異常 [P]。
- 解釈：
  - SPTPRAC：アドレスは Linux の GMU の基点（0x03D6A000）+ 0x80×4 なので正しい。Linux は a660 系でも `gmu_rmw` で書くが、読み戻しはしない。元値も 0 なので、この GPU ではこのレジスタは読むと 0 で、書いても値が残らない（RAZ/WI）可能性が高い [I]。
  - #19：Linux も読み戻しはしない。a660_hwcg は A660 用の表を流用しているので、A635 では bit18 のフィールドが実装されていない予約ビットの可能性がある [U]。
  - 「書いた値と全ビットが一致する」という判定は、hwcg の表には厳しすぎる [I]。

### 9.17.2 v55向け読み戻し判定の緩和（実機未実行）

SPTPRACのbit0クリア・セットは書き込みと直後の読み戻し記録だけにし、値の不一致を失敗にしない。表49個も読み戻しをAfter[]へ記録するが比較せず、不一致だけでは止めずに最後まで書く。breadcrumb・GX確認の失敗時は従来どおり通常の書き込みを中止し、SP停止を試みていれば必須のSP再開書き込みを行ってからOOB解除・slumberへ進む。

SP再開のbreadcrumb/GX確認で後から失敗しても、既に失敗していれば最初のStatus/Reasonを保持する。最初の失敗がSP再開時のbreadcrumb/GX確認なら、その失敗を返す。SPTPRACの読み戻しだけによるReason 9は今回から発生しない（番号は従来の記録解読用に予約）。CGC 3個、最後のCLOCK_CNTL、後片付けのCGC復元の比較は厳密なまま。

`GpuGmuGxHwcg`の480バイトの形式、Count、プローブ指定`0x3FE80`は変更しない。読み戻し不一致だけでほかの失敗がなければReason/Statusは0、Countは53となり、不一致は各Afterの生値で確認する。

ホスト試験を、各表項目の不一致でも全項目とCLOCK_CNTLまで進むこと、SPTPRACのクリア・セット不一致を記録して続けること、先行するbreadcrumb失敗を後続のSP読み戻しで上書きしないことに更新した。CGCとCLOCK_CNTLの不一致は引き続き失敗するケースも追加した。試験・版番号変更・ビルド・署名・配置・実機実行は未実施。

#### 9.17.3 結果（v55）

**結果（2026-11-12、v34-akat、Epinephrine v55 / 20.0.2.55、`EpiGpuProbe=0x3FE80`、23:46 の再起動後）：成功** [P]。**hwcg を ON にしたまま、GX の OFF と後片付けまで通った。**

- 全体：
  - `GpuGmuStatus=0`、NtStatus 0、KeepCx 0、`GpuCxStatus=0`。
  - CGC の復元は 0／0／0 に戻り、`CgcRestoreStatus=0`。
- `GpuGmuGxHwcg`：
  - Attempted 1、Reason 0、Status 0、Count 53、Skipped 0、Gdscr 0xF8222800、GxHm 0。
  - CGC：元値は 0／0／0、書き込み後は 0x00020202／0x00010111／0x00005555（一致）。
  - **`RBBM_CLOCK_CNTL` は 0 から 0x8AA8AA82 になり、読み戻しも一致した。**
  - SPTPRAC の 3 回の読み戻しは、v54 と同じですべて 0。
  - 表の元値 49 個はすべて 0。
- 表の 49 個のうち、47 個は書いた値と一致した。一致しなかったのは 2 個：

  | # | レジスタ（dword） | 書いた値 | 読み戻し | 落ちたビット |
  |---|---|---|---|---|
  | 19 | `CLOCK_HYST_RB_CCU0`（0x100） | 0x00040F00 | 0x00000F00 | bit18 |
  | 43 | `RBBM_ISDB_CNT`（0x533） | 0x00000182 | 0 | 全部 |

  - #19 は v54 と同じ結果で、再現した。
  - #43 は、書き込み専用か、デバッグ用（ISDB）で読み出せないレジスタの可能性がある [U]。
- これで `a6xx_set_hwcg(true)` に相当する処理を終えた。

### 9.18 次の段階：hwcg の後の単純な設定（stage D の計画）

出典は Linux master の `a6xx_gpu.c` の `hw_init`（hwcg の直後から `adreno_hw_init` の前まで）、`a6xx_catalog.c` の A635 の項目、`registers/adreno/a6xx.xml`、`a6xx_gmu.xml`、`a6xx_perfcntrs.xml`。事実の確認だけに使った。

#### 9.18.1 A635 での分岐

A635（chip id 0x06030500）の family は `ADRENO_6XX_GEN4` [L]。このため、`hw_init` の分岐は次のとおりになる [L]。

| 判定 | A635 |
|---|---|
| `adreno_is_a650_family`（GEN3 か GEN4） | 真 |
| `adreno_is_a660_family`（GEN4） | 真 |
| `adreno_is_a640_family`、`a610_family`、`a7xx` | 偽 |
| `adreno_is_a660`（revn 660 だけ） | 偽 |
| `hw_apriv`（quirk `ADRENO_QUIRK_HAS_HW_APRIV`） | 真 |
| `prim_fifo_threshold` | 0x00200200 |
| `gmem` | 512 KB（ただし a650 系は GMEM 範囲の設定を飛ばす） |
| `uche_trap_base` | 0x1FFFFFFFFF000 |

#### 9.18.2 書き込みの一覧（Linux の順）

アドレスはすべて dword 単位で、GPU の窓（0x03D00000）からの位置。64 ビットのレジスタは lo、hi の順に 2 dword を書く。

| # | レジスタ | dword | 値 | 備考 |
|---|---|---|---|---|
| 1 | `RBBM_GBIF_CLIENT_QOS_CNTL` | 0x011 | 0x3 | a650 系。#21 で 0 に書き直す |
| 2 | `RBBM_PERFCTR_GPU_BUSY_MASKED` | 0x50B | 0xFFFFFFFF | |
| 3 | `UCHE_WRITE_RANGE_MAX` lo／hi | 0xE05／0xE06 | 0xFFFFFFC0／0x0001FFFF | trap_base + 0xFC0 |
| 4 | `UCHE_TRAP_BASE` lo／hi | 0xE09／0xE0A | 0xFFFFF000／0x0001FFFF | |
| 5 | `UCHE_WRITE_THRU_BASE` lo／hi | 0xE07／0xE08 | 0xFFFFF000／0x0001FFFF | |
| — | `UCHE_GMEM_RANGE_MIN／MAX` | — | 書かない | a650 系は飛ばす [L] |
| 6 | `UCHE_FILTER_CNTL` | 0xE18 | 0x804 | |
| 7 | `UCHE_CACHE_WAYS` | 0xE17 | 0x4 | |
| 8 | `CP_ROQ_THRESHOLDS_2` | 0x8C2 | 0x02000140 | a650 系 |
| 9 | `CP_ROQ_THRESHOLDS_1` | 0x8C1 | 0x8040362C | a650 系 |
| 10 | `CP_LPAC_PROG_FIFO_SIZE` | 0xB34 | 0x20 | a660 系。xml では A7XX の名前だが、Linux は a660 系にも書く |
| 11 | `CP_MEM_POOL_SIZE` | 0x8C3 | 128（0x80） | |
| 12 | `PC_DBG_ECO_CNTL` | 0x9E00 | 0x00200200 | prim_fifo_threshold |
| 13 | `CP_AHB_CNTL` | 0x98D | 0x1 | AHB の既定の応答を ERROR にする。**§9.18.4 の注意を参照** |
| 14 | `RBBM_PERFCTR_CNTL` | 0x500 | 0x1 | 性能カウンタを ON |
| 15 | `CP_PERFCTR_CP_SEL(0)` | 0x8D0 | 0 | `PERF_CP_ALWAYS_COUNT`=0 |
| — | `a6xx_set_ubwc_config` | — | 今回は書かない | 値が UBWC の設定データに依存する。別の段階にする |
| 16 | `RBBM_INTERFACE_HANG_INT_CNTL` | 0x01F | 0x401FFFFF | `(1<<30)|0x1FFFFF`（A635 は既定の分岐） |
| 17 | `UCHE_CLIENT_PF` | 0xE19 | 0x81 | `BIT(7)|1` |
| 18 | `TPL1_BICUBIC_WEIGHTS_TABLE(0..4)` | 0xB608〜0xB60C | 0、0x3FE05FF4、0x3FA0EBEE、0x3F5193ED、0x3F0243F0 | a650 系 |
| 19 | `GPU_GMU_AO_GPU_CX_BUSY_MASK` | 0x23B0E | 0xFF000000 | GMU 側（CX、AO） |
| 20 | `GMU_CX_GMU_POWER_COUNTER_SELECT_0` | 0x1F841 | 下位 8 ビットを 0x20（`BIT(5)`）に rmw | GMU 側（CX） |
| 20b | `GMU_CX_GMU_POWER_COUNTER_ENABLE` | 0x1F840 | 1 | GMU 側（CX）。slumber の前に既存の処理が 0 に戻す |
| — | `a6xx_set_cp_protect` | — | 今回は書かない | 表が大きい（a660_protect）。別の段階にする |
| 21 | `CP_CHICKEN_DBG` | 0x841 | 0x1 | a660 系（a690 以外） |
| 21b | `RBBM_GBIF_CLIENT_QOS_CNTL` | 0x011 | 0x0 | a660 系。#1 の 3 を上書き |
| — | `UCHE_CMDQ_CONFIG` | — | 書かない | a660／a663 だけ。A635 は対象外 [L] |
| 22 | `CP_APRIV_CNTL` | 0x844 | 0x6E | `BIT(6)|BIT(5)|BIT(3)|BIT(2)|BIT(1)`（hw_apriv、a6xx） |
| — | `RBBM_INT_0_MASK` | 0x038 | 今回は書かない | 割り込みの処理がまだないので 0 のまま |

この後の `adreno_hw_init`、SQE の命令の基点、リングバッファ、`CP_SQE_CNTL=1`、`cp_init`、zap は、メモリ（IOVA）と SQE ファームウェアが要るので、stage D の範囲外。

#### 9.18.3 マップするページ

| ページ（物理） | dword の範囲 | 中のレジスタ | 状態 |
|---|---|---|---|
| 0x03D00000 | 0x000〜0x3FF | 0x011、0x01F | stage C で使用中 |
| 0x03D01000 | 0x400〜0x7FF | 0x500、0x50B | stage C で使用中 |
| 0x03D02000 | 0x800〜0xBFF | 0x841、0x844、0x8C1〜0x8C3、0x8D0、0x98D、0xB34 | stage B（0x842）で使用 |
| 0x03D03000 | 0xC00〜0xFFF | 0xE05〜0xE0A、0xE17〜0xE19 | stage B（0xE00）で使用 |
| 0x03D27000 | 0x9C00〜0x9FFF | 0x9E00 | stage B（0x9E01）で使用 |
| 0x03D2D000 | 0xB400〜0xB7FF | 0xB608〜0xB60C | stage B（0xB601）で使用 |
| 0x03D7E000 | 0x1F800〜0x1FBFF | 0x1F840、0x1F841 | GMU。既存の処理で使用中 |
| 0x03D8E000 | 0x23800〜0x23BFF | 0x23B0E | GMU のページ B。既存 |

新しいページは要らない [I]。

#### 9.18.4 注意点

- **`CP_AHB_CNTL=1`（#13）：** Linux のコメントは「AHB の既定のスレーブ応答を ERROR にする」[L]。CPU から存在しないレジスタを読んだときにバスエラー（SError）になるかどうかは分からない [U]。今の診断は存在するレジスタしか読まないが、安全のため次のどちらかにすることを提案する。
  - 案 A：最初の実行では #13 だけ飛ばし、別のビットで後から足す。
  - 案 B：書くが、書いた後の GX 側の読み出しを一覧の値の読み戻しだけに限る。
- **読み戻し：** v54/v55 で、書いた値が読み戻せないレジスタがあると分かった。stage D の読み戻しは全部を診断用の記録だけにし、止めるのは breadcrumb、GX の確認、map の失敗だけにすることを提案する。0x011 は 2 回書くので、記録は 2 回分とる。
- **GMU 側（#19〜#20b）：** CX 側なので、GX を切っても消えない [I]。元の値を記録し、teardown で戻す。ENABLE（0x1F840）は既存の slumber の処理が 0 にするので、二重に戻さなくてよい。
- **GX 側の元の値：** hwcg と同じく、GX を切ると消えるので戻さない [I]。Linux も戻さない。
- **順番の条件：** stage C（bit17）が成功してから行う。bit18 は bit17 を前提にする。

#### 9.18.5 提案する実装の形

- プローブのビット：bit18（0x40000）。`EpiGpuProbe=0x7FE80`。bit17 の前提が足りなければ、既存のとおり status 6 で拒む。
- breadcrumb：元の値の読み出しは 0x900+i、書き込みは 0x940+i、GMU 側の復元は 0x9A0+i（範囲は実装の都合で決めてよい）。
- 記録（`GpuGmuGxCfg` など）：
  - Attempted、Reason、Status、Count、Gdscr、GxHm。
  - 書いた各項目の Before と After。64 ビットのものは lo と hi を別の項目にする。
  - GMU 側の元の値 3 個、復元後の値、復元の Status。
- 期待：Before はすべて 0（v55 の時点で GX は起動直後の状態）。After は書いた値になるが、一部は実装されていないビットや書き込み専用のため違う値になりうる [U]。

#### 9.18.6 stage D の実装（実機未実行）

bit18 `EPI_GMU_PROBE_GX_CFG=0x40000` を追加。bit17とその全前提を必要とし、`0x7FE80` でstage C成功後、同じOOBの解除前に実行する。前提不足はワンショット解除・flush後、ハードウェアに触る前にstatus 6で拒否する。CP_AHB_CNTLは案Aを採用し、元値の読み取りも書き込みも含めない。追加の試験ビットは今回は作らない。

§9.18.2の順序を保ち、64ビット値をlo・hiに分けた30項目を実装した。先頭、+0x1000、+0x2000、+0x3000、+0x27000、+0x2D000の既知の6ページを一時的にRW・非キャッシュでmapし、GMUの2ページは既存mapを使う。全元値を保存してから書き始める。各元値読み取り前と各書き込み前にbreadcrumb保存・flushとGX確認を行う。書いた直後の読み戻しは全項目とも診断専用で、不一致だけでは止めない。map、breadcrumb、GX確認の失敗でそれ以降の書き込みを止め、取得済みmapをすべて解除してOOB解除・slumberへ進む。stage Cが失敗した場合はstage Dを呼ばずReason 8を記録する。

SELECT_0は保存した元値の下位8ビットだけを0x20に置き換える。QOSは3と0の2項目として記録し、それぞれのBeforeは書き始める前の同じ元値、Afterはそれぞれの書き込み直後の値になる。GX側の元値は復元しない。

CX側のBUSY_MASK、SELECT_0、ENABLEは、実際に書いたものだけをreset/idle確認とSMMU Disable成功後、CGC・クロック復元の前に元へ戻す。各復元は読み戻しを厳密に比較し、失敗しても残るCX項目を試みる。いずれかの復元・breadcrumbに失敗すればstatus 8 / KeepCx。ENABLEの元値はstage D開始前の値を既存のPowerCounterOriginalにも引き継ぎ、slumberで一時値1を保存し直さない。slumberは従来どおりENABLEに0を書く。復元時にすでに元値なら値の確認だけにし、既存の後段のENABLE復元は重ねて行わない。初期値が非0なら、その初期値へ戻す。GX/idle確認やSMMU Disableで先にKeepCxとなった場合は、従来どおりCX設定も保持する。stage D自体の失敗でも安全な後片付けが成功すればstatus 13。

診断 `GpuGmuGxCfg` はREG_BINARY、536バイト（134 DWORD）：`{Attempted, Reason, Status, Count, Gdscr, GxHm, Writes[30], CxBefore[3], CxRestored[3], CxRestoreStatus, CxWritten}`。Writesの各項目は `{Reg, Value, Before, After}` の16バイト。RegはGPU窓からのdword、Valueは実際の要求値（SELECT_0もRMW後の値）、順序は§9.18.2からCP_AHB_CNTLを除いて展開した順。Countは読み戻しまで完了した項目数（最大30）、Attemptedは最初の書き込み直前に1。Reasonの0〜6は従来と同じ、8は前段未完了。Status/CxRestoreStatusはNTSTATUSで未試行はSTATUS_NOT_FOUND、未読値は0xFFFFFFFF。CxBefore/CxRestoredの順序とCxWrittenのbit0〜2はBUSY_MASK、SELECT_0、ENABLE。CxWrittenは各書き込み直前に立てる。cleanup/keepの両経路とCX復元直後に保存する。

| breadcrumb | 内容 |
|---|---|
| 0x900〜0x91D | 30項目の元値保存（0x900はmap前にも使用） |
| 0x940〜0x95D | 同じ順序の書き込みと即時読み戻し |
| 0x9A0〜0x9A2 | CX 3項目の復元・確認 |

shim/ホスト試験に、30項目の順序、lo/hi、QOSの2記録、SELECTの上位ビット保持、不一致を無視した続行、各書き込み前のbreadcrumb失敗、元値記録中・mapの失敗、CXの復元と復元失敗、slumber後のENABLE二重書き込み回避を追加した。30組の定数と順序は仕様表との機械的照合で一致した。試験・版番号変更・ビルド・署名・配置・実機実行は未実施。UBWC、cp_protect、割り込みマスク、SQE、リングバッファ、CP起動は含めない。

#### 9.18.7 結果（v56）

**結果（2026-11-13、v34-akat、Epinephrine v56 / 20.0.2.56、`EpiGpuProbe=0x7FE80`、00:31 の再起動後）：成功** [P]。

- 全体：
  - `GpuGmuStatus=0`、NtStatus 0、KeepCx 0、`GpuCxStatus=0`。
  - hwcg（stage C）は v55 と同じく Reason 0、Count 53、`RBBM_CLOCK_CNTL=0x8AA8AA82`。
- `GpuGmuGxCfg`（536 B）：
  - Attempted 1、Reason 0、Status 0、Count 30、Gdscr 0xF8222800、GxHm 0。
  - CX 側 3 項目の元値は 0／0／0、復元後も 0／0／0、`CxRestoreStatus=0`、CxWritten 7。
- 30 項目のうち 28 項目は、書いた値が読み戻せた。違ったのは 2 項目：

  | # | レジスタ（dword） | 書いた値 | 読み戻し | 解釈 |
  |---|---|---|---|---|
  | 1 | `RBBM_PERFCTR_GPU_BUSY_MASKED`（0x50B） | 0xFFFFFFFF | 0x002F7FFF | 実装されているビットだけが残る [I] |
  | 10 | `CP_ROQ_THRESHOLDS_2`（0x8C2） | 0x02000140 | 0 | 読むと 0。書き込み専用か、この GPU にない [U] |

- 元の値が 0 でなかった項目（リセット直後の既定値と見られる [I]）：

  | # | レジスタ（dword） | 元の値 |
  |---|---|---|
  | 2、3 | `UCHE_WRITE_RANGE_MAX` lo／hi（0xE05／0xE06） | 0xFFFFFFC0／0x0001FFFF（Linux の値と同じ） |
  | 9 | `UCHE_CACHE_WAYS`（0xE17） | 0x00040000 |
  | 14 | `PC_DBG_ECO_CNTL`（0x9E00） | 0x00180000 |
  | 17 | `RBBM_INTERFACE_HANG_INT_CNTL`（0x01F） | 0x0FFFFFFF |

- #28（QOS を 0 に戻す 2 回目）の Before は 0。元の値は、どの書き込みよりも先に 30 項目まとめて読むので、#0 で書いた 3 は映っていない。
- これで、hwcg の後から `adreno_hw_init` の前までの単純な設定を、`CP_AHB_CNTL`、UBWC、cp_protect、割り込みマスクを除いて終えた。

### 9.19 次の段階：UBWC、cp_protect、CP_AHB_CNTL（stage E／F の計画）

出典は Linux master の `a6xx_gpu.c`（`a6xx_set_ubwc_config`、`a6xx_set_cp_protect`、`hw_init`）、`a6xx_gpu.h`（`A6XX_PROTECT_*`）、`a6xx_catalog.c`（`a660_protect`）、`drivers/soc/qcom/ubwc_config.c`、`include/linux/soc/qcom/ubwc.h`、`registers/adreno/a6xx.xml`。事実の確認だけに使った。

#### 9.19.1 UBWC の設定値

- `ubwc_config.c` で `qcom,sm7325` は `ubwc_3_1_hbb14`。`ubwc_enc_version` は UBWC_3_1（0x30010000）、`highest_bank_bit` は 14、flags は 0 [L]。sc7280 と qcm6490 も同じデータ [L]。
- `a6xx_set_ubwc_config` の中間値（A635 で計算した）[L]：

  | 名前 | 計算 | 値 |
  |---|---|---|
  | hbb | 14 − 13 | 1 |
  | hbb_hi／hbb_lo | hbb >> 2／hbb & 3 | 0／1 |
  | rgb565_predicator | 版 ≥ 4.0 | 0 |
  | level2_swizzling_dis | 3.1 なので LVL2 は有効 | 0 |
  | ubwc_mode | 版 == 1.0 | 0 |
  | amsbc | 版 ≥ 3.0 | 1 |
  | min_acc_len_64b | 版 == 1.0 | 0 |
  | uavflagprd_inv | a650 系 | 2 |
  | macrotile_mode | 版 ≥ 3.1 | 1 |

- 書き込み（Linux の順。A7XX だけの部分は飛ばす）：

  | # | レジスタ | dword | 式 | 値 |
  |---|---|---|---|---|
  | U1 | `RB_NC_MODE_CNTL` | 0x8E08 | amsbc<<4 \| hbb_lo<<1 | 0x12 |
  | U2 | `TPL1_NC_MODE_CNTL` | 0xB604 | hbb_lo<<1 | 0x2 |
  | U3 | `SP_NC_MODE_CNTL` | 0xAE02 | uavflagprd_inv<<4 \| hbb_lo<<1 | 0x22 |
  | U4 | `UCHE_MODE_CNTL` | 0xE01 | min_acc_len_64b<<23 \| hbb_lo<<21 | 0x00200000 |
  | U5 | `RBBM_NC_MODE_CNTL` | 0x534 | macrotile_mode | 0x1 |

- Linux では、`CP_PERFCTR_CP_SEL(0)` の直後（stage D の #16 と #17 の間）に呼ばれる [L]。

#### 9.19.2 cp_protect の値

- `CP_PROTECT_CNTL`（dword 0x84F）= ACCESS_PROT_EN（bit0）| ACCESS_FAULT_ON_VIOL_EN（bit1）| LAST_SPAN_INF_RANGE（bit3）= **0xB** [L]。
- 各項目の形 [L]：
  - `A6XX_PROTECT_NORDWR(reg, len)` = `(1<<31) | ((len & 0x3FFF) << 18) | (reg & 0x3FFFF)`。読み書きの両方を禁止する。
  - `A6XX_PROTECT_RDONLY(reg, len)` は bit31 を立てない。読むことは許す。
- `a660_protect` は 41 項目で、count_max は 48 [L]。書き方は次のとおり [L]：
  - 項目 0〜39 を `CP_PROTECT(0..39)`（dword 0x850〜0x877）に書く。値が 0 の項目は飛ばすが、a660 の表には 0 の項目はない。
  - 最後の項目 40 は `CP_PROTECT(47)`（dword 0x87F）に書く。CNTL の bit3 と組み合わせて「その番地から末尾まで」の意味になる。
  - `CP_PROTECT(40..46)`（0x878〜0x87E）は書かない。
  - xml の配列の長さは 32 だが、Linux は 48 個目まで使う。
- 書く値（Linux のマクロから機械的に計算した）：

  | 項目 | dword | 値 | 項目 | dword | 値 |
  |---|---|---|---|---|---|
  | 0 | 0x850 | 0x13FC0000 | 21 | 0x865 | 0x876C9624 |
  | 1 | 0x851 | 0x00140501 | 22 | 0x866 | 0x80449E60 |
  | 2 | 0x852 | 0x0BD0050B | 23 | 0x867 | 0x861C9E78 |
  | 3 | 0x853 | 0x8000050E | 24 | 0x868 | 0x873CA630 |
  | 4 | 0x854 | 0x80000510 | 25 | 0x869 | 0x8000AE02 |
  | 5 | 0x855 | 0x80000534 | 26 | 0x86A | 0x84BCAE50 |
  | 6 | 0x856 | 0x82080800 | 27 | 0x86B | 0x8000B604 |
  | 7 | 0x857 | 0x802008A0 | 28 | 0x86C | 0x8018B608 |
  | 8 | 0x858 | 0x809008AB | 29 | 0x86D | 0x8004BE02 |
  | 9 | 0x859 | 0x02B808DE | 30 | 0x86E | 0x857CBE20 |
  | 10 | 0x85A | 0x81340900 | 31 | 0x86F | 0x97FCD000 |
  | 11 | 0x85B | 0x89C8098D | 32 | 0x870 | 0xAFFCF000 |
  | 12 | 0x85C | 0x80040E00 | 33 | 0x871 | 0x7FFCFC00 |
  | 13 | 0x85D | 0x80300E03 | 34 | 0x872 | 0xFFFD8400 |
  | 14 | 0x85E | 0x830C3C00 | 35 | 0x873 | 0xFFFDA400 |
  | 15 | 0x85F | 0x7FFC3CC4 | 36 | 0x874 | 0x910DF400 |
  | 16 | 0x860 | 0x873C8630 | 37 | 0x875 | 0x01EDF844 |
  | 17 | 0x861 | 0x80008E00 | 38 | 0x876 | 0x8001F860 |
  | 18 | 0x862 | 0x80008E08 | 39 | 0x877 | 0x806DF887 |
  | 19 | 0x863 | 0x807C8E50 | 40 → (47) | 0x87F | 0x8001F8C0 |
  | 20 | 0x864 | 0x89FC8E80 | | | |

- 元の a660 の表の (reg, len) の組：項目 0 = RDONLY(0x00000, 0x4FF)、項目 11 = NORDWR(0x0098D, 0x272)、項目 31 = NORDWR(0x0D000, 0x5FF)、項目 40 = NORDWR(0x1F8C0, 0) など。全項目は Linux の `a660_protect_regs` のとおり。
- Linux では、GMU の電力カウンタの直後（stage D の #20b と #21 の間）に呼ばれる [L]。
- この保護は CP（SQE）が出すレジスタアクセスにだけ効く。CPU から AHB 経由で触る分には効かない [I]。CP はまだ動かしていないので、今書いても動作は変わらない [I]。

#### 9.19.3 CP_AHB_CNTL

- dword 0x98D に 0x1 を書く。Linux のコメントは「AHB の既定のスレーブ応答を ERROR にする」[L]。
- 意味が CPU 側のアクセスにも及ぶかどうかは分からない [U]。今の診断が読むのは、存在が確かめられたレジスタだけ。
- 別のビットにして、ほかの段階が全部通った後に、単独で 1 回だけ試すことを提案する。

#### 9.19.4 マップするページ

| ページ（物理） | dword の範囲 | 使う番地 | 状態 |
|---|---|---|---|
| 0x03D01000 | 0x400〜0x7FF | 0x534 | 使用中 |
| 0x03D02000 | 0x800〜0xBFF | 0x84F、0x850〜0x877、0x87F、0x98D | 使用中 |
| 0x03D03000 | 0xC00〜0xFFF | 0xE01 | 使用中 |
| 0x03D23000 | 0x8C00〜0x8FFF | 0x8E08 | stage B（0x8E05）で使用 |
| 0x03D2B000 | 0xAC00〜0xAFFF | 0xAE02 | stage B（0xAE01）で使用 |
| 0x03D2D000 | 0xB400〜0xB7FF | 0xB604 | 使用中 |

新しいページは要らない [I]。

#### 9.19.5 提案する実装の形

- **stage E（bit19 = 0x80000、`EpiGpuProbe=0xFFE80`）：** UBWC 5 個、`CP_PROTECT_CNTL`、protect 41 個の計 47 書き込み。
  - Linux の位置どおりに stage D の途中へ差し込むと、stage D の記録の形が変わる。stage D の直後にまとめて行うことを提案する。どちらも CP が動く前の静的な設定なので、順番による差はないと見ている [I]。
  - 読み戻しは記録だけにする。止めるのは breadcrumb、GX の確認、map の失敗だけ。
  - GX 側だけなので、元の値は戻さない（GX を切ると消える）[I]。
- **stage F（bit20、`EpiGpuProbe=0x1FFE80`）：** `CP_AHB_CNTL=1` だけを書く。
  - 書いた後に、stage D で書いたレジスタのいくつか（たとえば 0x011、0x500、0xE17）を読み、値が変わらず読めて SError が出ないことを確かめる。
- **書かないもの：** `RBBM_INT_0_MASK`（割り込みの処理がまだない）。
- stage F が通れば、`adreno_hw_init` の前の設定はすべて終わる。その次はメモリが要る段階に入る（SQE ファームウェアの読み込み、`CP_SQE_INSTR_BASE`、リングバッファ、`CP_SQE_CNTL=1`、`cp_init`）。

#### 9.19.6 stage E の実装（実機未実行）

bit19 `EPI_GMU_PROBE_STAGE_E=0x80000` を追加。bit18とその全前提が必要で、`EpiGpuProbe=0xFFE80` のとき、stage D成功後、同じOOBの解除前に実行する。前提不足はワンショット解除・flush後、ハードウェアアクセス前にstatus 6で拒否する。stage F（bit20）は未実装として同じくstatus 6で拒否し、CP_AHB_CNTLを読んだり書いたりしない。既存の`0x7FE80`までの設定手順と後片付けは維持する。

書く順序はUBWC 5個、CP_PROTECT_CNTL、保護表41個の計47個。保護表の項目0〜39は0x850〜0x877、最後の項目40は0x87Fへ書く。0x878〜0x87Eは元値読み取りにも書き込みにも含めない。定数と順序は§9.19.1/9.19.2の表との機械的照合で47組すべて一致した。

既知の6ページ（GPU窓の+0x1000、+0x2000、+0x3000、+0x23000、+0x2B000、+0x2D000）だけを一時的にRW・非キャッシュでmapする。全47個の元値を保存してから書き始める。各元値読み取り・各書き込みの前にはbreadcrumb保存・flushとGX確認を行い、各書き込み直後に同じレジスタを読み返す。読み戻しは診断だけで、不一致によって止めない。map、breadcrumb、GX確認の失敗時には後続のstage E書き込みを止め、取得済みmapをすべて解除して既存のOOB解除・slumber・resetへ進む。元値の復元はしない。stage D未完了ならstage Eには触らずReason 8を記録する。stage Eだけの失敗でも安全な後片付けが成功すればstatus 13、従来の安全確認や後片付けに失敗すればstatus 8 / KeepCx。stage DのCX復元、CGC復元、GX OFF確認の扱いは変えない。

追加診断 `GpuGmuGxStageE` はREG_BINARY、776バイト（194 DWORD）：`{Attempted, Reason, Status, Count, Gdscr, GxHm, Writes[47]}`。Writesの各項目は16バイトの `{Reg, Value, Before, After}`。RegはGPU窓からのdword、Valueは要求値で、順序はUBWC[5]、CP_PROTECT_CNTL、protect[41]。Attemptedは最初の書き込み直前に1、Countは読み戻し完了までの項目数（最大47）。Reasonは0=完了、1=未到達、2=OOB ACK失敗、3=GDSCR OFF、4=GX HM不成立、5=map失敗、6=breadcrumb失敗、8=前段未完了。StatusはNTSTATUS、未試行はSTATUS_NOT_FOUND、未読値は0xFFFFFFFF。cleanup/keepの両経路で保存する。

| breadcrumb | 内容 |
|---|---|
| 0xA00〜0xA2E | 元値保存前のflush・GX確認（0xA00はmap前にも使用） |
| 0xA40〜0xA6E | 同じ順序での書き込みと即時読み戻し |

shim/ホスト試験に、47個の順序・値と全元値の保存、最後の保護項目の47番配置、40〜46番に触れないこと、各項目の読み戻し不一致でも最後まで進むこと、各書き込み前のbreadcrumb失敗、元値記録中・map・GX確認の失敗で書き込まないことを追加した。試験・版番号変更・ビルド・署名・配置・実機実行は未実施。割り込みマスク、stage F、SQE、リングバッファ、CP起動は含めない。

#### 9.19.7 結果（v57）

**結果（2026-11-13、v34-akat、Epinephrine v57 / 20.0.2.57、`EpiGpuProbe=0xFFE80`、00:49 の再起動後）：成功** [P]。

- 全体：
  - `GpuGmuStatus=0`、NtStatus 0、KeepCx 0、`GpuCxStatus=0`。
  - 前提の段階も v56 と同じ結果だった：
    - hwcg：Reason 0、Count 53、`RBBM_CLOCK_CNTL=0x8AA8AA82`。
    - stage D：Reason 0、Count 30、CX の復元 0。
- `GpuGmuGxStageE`（776 B）：
  - Attempted 1、Reason 0、Status 0、Count 47、Gdscr 0xF8222800、GxHm 0。
  - **47 項目すべてで、書いた値がそのまま読み戻せた。**
  - `CP_PROTECT_CNTL`（0x84F）、`CP_PROTECT(0..39)`、`CP_PROTECT(47)` は、元の値が 0 だった。
- UBWC の 5 個のうち 4 個は、元の値が 0 ではなかった（リセット直後の既定値と見られる [I]）：

  | レジスタ（dword） | 元の値 | 書いた値 |
  |---|---|---|
  | `RB_NC_MODE_CNTL`（0x8E08） | 0x2 | 0x12（amsbc を追加） |
  | `TPL1_NC_MODE_CNTL`（0xB604） | 0x2 | 0x2（同じ） |
  | `SP_NC_MODE_CNTL`（0xAE02） | 0x2 | 0x22（uavflagprd_inv を追加） |
  | `UCHE_MODE_CNTL`（0xE01） | 0x00200000 | 0x00200000（同じ） |
  | `RBBM_NC_MODE_CNTL`（0x534） | 0x1 | 0x1（同じ） |

  - 既定値の hbb_lo はすでに 1（highest bank bit 14）で、macrotile も有効になっていた。sm7325 向けの既定値と見られる [I]。
- これで、`adreno_hw_init` の前の設定で残っているのは `CP_AHB_CNTL`（stage F）と、割り込みのマスクだけになった。

#### 9.19.8 stage F の仕様（CP_AHB_CNTL）

- **ビット：** bit20（0x100000）、`EpiGpuProbe=0x1FFE80`。stage E（bit19）が成功していることを前提にする。前提を満たさなければ、既存のとおり拒否する。
- **場所：** stage E の直後で、OOB を解除する前。
- **手順：**
  1. breadcrumb を残し、GX の確認をする（ほかの段階と同じ）。
  2. `CP_AHB_CNTL`（dword 0x98D、ページ 0x03D02000）の元の値を読む。
  3. breadcrumb と GX の確認をしてから、0x1 を書き、すぐに読み戻す。
  4. 書いた後の確認として、次の 4 個を 1 個ずつ読む。読む前には毎回 breadcrumb を残す。どれも v56／v57 で値が分かっているレジスタ：

     | レジスタ | dword | 期待値（v56／v57） |
     |---|---|---|
     | `RBBM_GBIF_CLIENT_QOS_CNTL` | 0x011 | 0 |
     | `RBBM_PERFCTR_CNTL` | 0x500 | 1 |
     | `UCHE_CACHE_WAYS` | 0xE17 | 4 |
     | `CP_PROTECT_CNTL` | 0x84F | 0xB |

  5. 書いた後の読み出しで止まった場合は、breadcrumb で、どの読み出しで止まったかが分かるようにする。
- **判定：** 読み戻しと 4 個の確認は、記録するだけにする。値が違っていても止めない。止めるのは、breadcrumb、GX の確認、map が失敗したときだけ。
- **元の値：** GX 側なので戻さない（GX を切ると消える）[I]。
- **記録（例 `GpuGmuGxStageF`）：** Attempted、Reason、Status、Count、Gdscr、GxHm、Before、After、Check[4]。
- **breadcrumb の例：** 0xB00（開始）、0xB01（元の値を読む）、0xB02（書き込み）、0xB10〜0xB13（4 個の確認）。
- **期待：** After=1、Check は表の値のとおり。SError やハングは起きない [U]。

#### 9.19.9 stage F の実装（実機未実行）

bit20 `EPI_GMU_PROBE_STAGE_F=0x100000` の拒否を解除し、bit19とその全前提を必要とする`0x1FFE80`を追加した。stage E成功直後、同じOOBの解除前にstage Fを実行する。前提不足はワンショット解除・flush後、ハードウェアアクセス前にstatus 6で拒否する。stage E未完了ならstage Fを呼ばずReason 8を残す。`0xFFE80`までの手順は変更していない。

GPU窓の先頭4ページを一時的にRW・非キャッシュでmapする。0xB00を保存・flushしてGXを確認してからmapし、0xB01の保存・flushとGX再確認後にCP_AHB_CNTL（0x98D）の元値を読む。0xB02で同じ確認を行ってから1を書き、直後に同じレジスタを読み返す。続いて0xB10〜0xB13で1個ずつ保存・flushとGX確認を行い、QOS（0x011）、PERFCTR_CNTL（0x500）、CACHE_WAYS（0xE17）、CP_PROTECT_CNTL（0x84F）の順に読む。

AfterとCheckは診断専用で、期待値との差によって止めない。map、breadcrumb、GX確認に失敗した場合だけ残りのstage Fアクセスを止める。取得したmapはすべて解除し、従来どおりOOB解除・slumber・resetと後片付けへ進む。CP_AHB_CNTLの元値復元はしない。安全な後片付けが成功すればstage Fの失敗はstatus 13、従来の安全確認や復元に失敗すればstatus 8 / KeepCx。stage DのCX設定やCGCの復元は維持する。割り込みマスク、SQE、リングバッファ、CPの起動は追加しない。

`GpuGmuGxStageF` はREG_BINARY、48バイト（12 DWORD）：`{Attempted, Reason, Status, Count, Gdscr, GxHm, Before, After, Check[4]}`。Before/AfterはCP_AHB_CNTL、Checkは上記4個の順。Attemptedは1を書き込む直前に1、Countは書き込み後に読み終えたCheckの個数（0〜4、CP_AHB_CNTLの読み戻しは含めない）。Reasonは0=完了、1=未到達、2=OOB ACK失敗、3=GDSCR OFF、4=GX HM不成立、5=map失敗、6=breadcrumb失敗、8=前段未完了。StatusはNTSTATUS、未試行はSTATUS_NOT_FOUND、未読値は0xFFFFFFFF。cleanup/keepの両経路で保存する。SErrorなどで戻らない場合の位置は、各アクセスの直前にflushしたbreadcrumbで確認する。

shim/ホスト試験に、stage FでだけCP_AHB_CNTL書き込みを許す仕組み、1回の書き込みと4個の確認、すべての読み戻し不一致を無視した続行、開始・元値・書き込み・各確認前のbreadcrumb失敗、map失敗、確認途中のGX状態不成立で残りを読まないことを追加した。試験・版番号変更・ビルド・署名・配置・実機実行は未実施。

#### 9.19.10 結果（v58）

**結果（2026-11-13、v34-akat、Epinephrine v58 / 20.0.2.58、`EpiGpuProbe=0x1FFE80`、09:58 の起動後）：成功** [P]。

- 全体：`GpuGmuStatus=0`、NtStatus 0、KeepCx 0、`GpuCxStatus=0`。stage E は v57 と同じく Reason 0、Count 47。
- `GpuGmuGxStageF`（48 B）：
  - Attempted 1、Reason 0、Status 0、Count 4、Gdscr 0xF8222800、GxHm 0。
  - **`CP_AHB_CNTL` は、元の値がすでに 1 だった。** 1 を書いた後の読み戻しも 1。値は変わっていない。
  - 書いた後に読んだ 4 個は、期待どおりだった：QOS 0、PERFCTR_CNTL 1、CACHE_WAYS 4、CP_PROTECT_CNTL 0xB。
  - SError やハングは起きなかった。
- 解釈：この GPU では、リセット直後から AHB の既定の応答が ERROR になっていると見られる [I]。これまでの段階も、この設定のもとで問題なく動いていた。
- これで、`adreno_hw_init` の前の設定は、割り込みのマスクを除いてすべて終えた。

### 9.20 次の大きな段階：SQE、リングバッファ、CP の起動（調査）

出典は Linux master の次のファイル。事実の確認だけに使った。

- `a6xx_gpu.c`：`hw_init` の後半、`a6xx_ucode_load`、`a6xx_ucode_check_version`、`a6xx_cp_init`、`a6xx_flush`、`fenced_write`、`a6xx_idle`、`a6xx_get_rptr`、`a6xx_zap_shader_init`
- `adreno_gpu.c`：`adreno_fw_create_bo`、`adreno_hw_init`、`adreno_idle`
- `adreno_gpu.h`：`PKT7`、`PM4_PARITY`
- `msm_gpu.h`、`msm_ringbuffer.h`
- `registers/adreno/{a6xx.xml, adreno_common.xml, adreno_pm4.xml}`
- `kodiak.dtsi`、`sm7325-nothing-spacewar.dts`

#### 9.20.1 Linux の順番（割り込みマスクの後）

1. `RBBM_INT_0_MASK` を書く（今は飛ばす）。
2. `adreno_hw_init`：
   - SCM で `qcom_scm_set_gpu_smmu_aperture(0)` を呼ぶ（使えるときだけ）[L]。CP が自分でページテーブルを切り替えるための設定で、今は要らないと見ている [I]。Windows には SCM の API がないので、どのみち呼べない。
   - リングとメモリの中身を初期化する（ソフトウェア側だけ）。
3. `CP_SQE_INSTR_BASE`（dword 0x830／0x831、64 ビット）に SQE の IOVA を書く。
4. `CP_RB_BASE`（0x800／0x801）にリングバッファの IOVA を書く。
5. `CP_RB_CNTL`（0x802）に `MSM_GPU_RB_CNTL_DEFAULT` を書く。hw_apriv なので `NO_UPDATE`（bit27）は立てない [L]。
6. `CP_RB_RPTR_ADDR`（0x804／0x805）に、RPTR の影の IOVA を書く（hw_apriv のとき）[L]。
7. `CP_SQE_CNTL`（0x808）= 1：SQE を動かす。
8. `a6xx_cp_init`：リングに `CP_ME_INIT` を置き、WPTR を進め、空になるまで待つ。
9. zap shader を読み込み、`CP_SET_SECURE_MODE 0` を送る。zap がなければ `RBBM_SECVID_TRUST_CNTL`（0xF400）= 0 を書く（§9.20.5）。
10. OOB GPU_SET を解除する。

#### 9.20.2 メモリに置くもの

| 名前 | 大きさ | 中身 | GPU から見た属性 |
|---|---|---|---|
| SQE | ファイルの大きさ − 4 | `a660_sqe.fw` の **先頭 4 バイトを飛ばした残り**（`adreno_fw_create_bo` は `&fw->data[4]` からコピーする）[L] | WC、GPU からは読み出し専用 |
| リングバッファ | 32 KB（`MSM_GPU_RINGBUFFER_SZ`） | PM4 のパケット | WC |
| RPTR の影 | 4 バイト × リング数（1） | CP が RPTR を書き込む | WC、**特権**（`MSM_BO_MAP_PRIV`）。APRIV（stage D で 0x6E）によって CP の特権アクセスになる [L] |
| memptrs | `struct msm_rbmemptrs` | rptr、fence など | 今回の最初の試験では使わない |

- 電話の純正イメージの `stock-rom/vx/firmware/a660_sqe.fw` は 40496 バイト [P]。
  - 先頭の 8 dword は 0x00000000、0x016DC094、0x0100278B、0x016DC071、0x88121F18、0x88131F98、0x88020001、0xA8020080。
  - 4 バイト飛ばした後の buf[0] は 0x016DC094。
  - `a6xx_ucode_check_version` は、a660_sqe.fw の版を調べない（最初から安全とみなす）[L]。
- `MSM_GPU_RB_CNTL_DEFAULT` = BUFSZ(ilog2(32768/8) = 12) | BLKSZ(ilog2(32/8) = 2) << 8 = **0x0000020C** [L]。BUFSZ は bit0〜5、BLKSZ は bit8〜13（`adreno_common.xml`）。

#### 9.20.3 SMMU（GPU 側のストリーム）

- DT の GPU のノードは `iommus = <&adreno_smmu 0 0x400>, <&adreno_smmu 1 0x400>` [L]。**CP（GPU 本体）のストリーム ID は 0 と 1**（mask 0x400）。GMU は 5 [L]。
- 今の `epi_smmu` は、SMR0 = ID 5／mask 0x400 だけを CB0 に向けている。sCR0 の USFCFG=1 なので、ID 0／1 のアクセスは一致する SMR がないとフォルトになる（G1c-1）[P]。
- 必要な追加（文章だけ。実装はユーザー）：
  - ID 0 と 1 を受ける SMR を足す。たとえば ID 0／mask 0x401 で 1 本、または ID 0 と ID 1 で 1 本ずつ。SMR は全部で 6 本ある [P]。
  - 向け先の CB は、GMU と同じ CB0 にしてページテーブルを共有するのがいちばん簡単 [I]。IOVA は GMU の領域（0x4000〜、0x60000000〜）と重ならない場所にする。
  - Linux は GPU 用に別のドメイン（CB）を使う。共有にするか分けるかは、ユーザーが決める。
  - RPTR の影は特権（PRIVILEGED）属性で張り、SQE は読み出し専用で張る。
- 番地の幅：ADDR_MODE=1（stage B）なので、CP は 64 ビットの番地を使う。今の CB0 の TCR は 32 ビットの IOVA 向けなので、IOVA は 4 GB 未満に置く [I]。

#### 9.20.4 CP_ME_INIT と WPTR

- パケットの形 [L]：
  - `PKT7(op, cnt)` = 0x70000000 | cnt | PM4_PARITY(cnt) << 15 | (op & 0x7F) << 16 | PM4_PARITY(op) << 23。
  - PM4_PARITY は、32 ビットを 4 ビットずつ XOR した値を n として (0x9669 >> n) & 1。
- `CP_ME_INIT` は opcode 0x48、本体は 8 dword [L]。ヘッダを計算すると **0x70C80008**。
- リングの最初の 9 dword：

  | 位置 | 値 | 意味（Linux のコメント） |
  |---|---|---|
  | 0 | 0x70C80008 | ヘッダ |
  | 1 | 0x0000002F | 有効にする項目のマスク |
  | 2 | 0x00000003 | 複数のハードウェアコンテキスト |
  | 3 | 0x20000000 | エラー検出 |
  | 4、5 | 0、0 | ヘッダダンプなし |
  | 6 | 0 | ワークアラウンドなし |
  | 7、8 | 0、0 | 埋め草 |

- WPTR を進める：
  - `CP_RB_WPTR`（0x807）に 9（dword 単位）を書く。
  - Linux は `fenced_write` を使う。書いた後に `GMU_AHB_FENCE_STATUS` を見て、フェンスに落とされていれば書き直す [L]。
  - OOB GPU_SET を取っている間は、フェンスは開いていると見ている [I]。
- 空になるまで待つ（`a6xx_idle`）[L]：
  1. RPTR の影（メモリ）が WPTR（9）と等しくなる。hw_apriv なので、レジスタではなく影を見る（`a6xx_get_rptr`）。
  2. `RBBM_STATUS`（0x210）が、bit0（CP_AHB_BUSY_CX_MASTER）以外すべて 0。
  3. `RBBM_INT_0_STATUS`（0x201）の bit23（RBBM_HANG_DETECT）が 0。
  4. GMU も idle（`a6xx_gmu_isidle`）。
- 失敗したときのために、`CP_RB_RPTR`（0x806）、`CP_HW_FAULT`（0x821）、`RBBM_INT_0_STATUS`、SMMU の FSR／FAR も記録することを提案する。

#### 9.20.5 zap shader と SECVID_TRUST_CNTL（大きな障害）

- Linux は、`cp_init` の後で zap shader（`a660_zap.mbn`）を SCM の PAS で TZ に読み込ませる [L]。
  - spacewar の DT では `qcom/sm7325/nothing/spacewar/a660_zap.mbn`。
  - 成功したら、リングで `CP_SET_SECURE_MODE 0`（ヘッダ 0x70E60001、本体 0）を送り、CP を安全モードから出す [L]。
- zap がない場合は、`RBBM_SECVID_TRUST_CNTL`（0xF400）= 0 を直接書く [L]。
  - ただし Linux のコメントは、推測が外れていればこのレジスタへのアクセスは塞がれ、すぐに権限違反が起きる、と書いている [L]。
- 量産の電話では TZ が zap を前提に設定しているはずなので、0xF400 は塞がれている可能性が高い [I]。GPU PDC を読んだときのように、電話がリセットされるおそれもある [U]。
- 純正イメージには `a660_zap.mdt`、`.b00`〜`.b02`、`.elf` がある [P]。しかし Windows から TZ の PAS を呼ぶ手段がない（qcscm は軽々しく戻さない方針）。
- **結論：最初の CP の試験は zap の手前（`cp_init` の idle 確認）で止める。0xF400 は読みも書きもしない。** zap は別の課題として切り分ける。
  - CP が安全モードのままでも、`CP_ME_INIT` の処理と RPTR の書き戻しはできるはず [U]。

#### 9.20.6 後片付け

- Linux の通常の停止（`a6xx_pm_suspend`）は、SQE を止めずに、バスを halt してから GX を落とす [L]。エラー回復のときだけ、`CP_SQE_CNTL=3` で SQE を止める [L]。
- 今の後片付けの順番は、バスの halt → slumber（GX OFF）→ SMMU の Disable → メモリの解放。こうすると、CP がメモリを触らなくなってから SMMU を外すことになるので、この順番を守る [I]。
- メモリ（SQE、リング、影）の解放は、SMMU を Disable した後に行う。Disable が失敗したら解放しない（既存の規則と同じ）。

#### 9.20.7 段階の提案

| 段階 | ビット | 中身 | CP は動くか |
|---|---|---|---|
| G-1 | bit21 | メモリ 3 つの確保と SMMU への map（ID 0／1 の SMR を追加）、SQE の中身のコピー、`CP_SQE_INSTR_BASE`、`CP_RB_BASE`、`CP_RB_CNTL`、`CP_RB_RPTR_ADDR` を書いて読み戻す | 動かさない |
| G-2 | bit22 | G-1 の後に `CP_SQE_CNTL=1`、ME_INIT を置いて WPTR=9、idle を待つ（タイムアウト付き） | 動かす |
| Z | 未定 | zap shader／SECVID_TRUST_CNTL | 別途調査 |

- G-1 は、SMMU の変更（ユーザーの担当）が中心になる。
- G-2 が成功すれば、CP の SQE が動き、GPU が初めて命令を実行したことになる。
- G-2 の前に、stage F（`CP_AHB_CNTL`）を済ませる。

#### 9.20.8 G-1の実装（実機未実行）

bit21 `EPI_GMU_PROBE_G1=0x200000` を追加した。stage Fと全前提を必要とし、`EpiGpuProbe=0x3FFE80` で実行する。前提不足はワンショット解除・flush後にstatus 6で拒否する。G-2（bit22）は未実装として拒否する。今回の範囲には、ユーザー確認によりSMMU・メモリだけでなくCPの7レジスタ設定も含めた。CP_SQE_CNTL、CP_RB_WPTR、ME_INIT、zap、SECVID_TRUST_CNTLは追加していない。

**SMMU：** `EpiSmmuConfigureGpuStreams()` は無効なコンテキストへのソフトウェア上の指定だけを行う。Enable時にGPU用SMR1（byte offset 0x804、ID 0／mask 0x401、値0x84010000）を追加し、S2CR1（0xC04、値0）でGMUと同じCB0・ページテーブルを共有する。ID 0/1とbit10付きの0x400/0x401を受け、GMUのID 5/0x405とは重ならない。GMUのSMR0は変更しない。既存の全SMR無効・全CB停止の前提確認も維持する。

EnableはSMR1/S2CR1の元値も保存し、S2CR1設定→TLB同期→CB0/GMU SMR有効化→GPU SMR有効化の順に進める。DisableはGPU SMR無効化→GMU SMR無効化→CB停止→TLB同期→GPU S2CRと既存設定の復元→CB/SMR保存値の復元まで成功してから所有権を解放する。追加の比較にも最初の不一致記録を使う。追加の無効化・復元失敗でもctx・ページテーブル・データ・CXを保持し、後でDisableを再試行できる。既存のGpuSmmuDisableWritesは11項目のままで、S2CR1などの追加項目は後述の別診断に残す。

**ファイルとメモリ：** `C:\Epinephrine\fw\a660_sqe.fw` を、GMUファイルと同じフォルダからCX窓に入る前に読む。ファイル長40,496、先頭DWORD 0、次のDWORD 0x016DC094を確認し、完全な読み取りに成功したときだけ進む。`GpuSqeFwStatus`はNTSTATUS、`GpuSqeFwLen`は完全に読み終えたファイル長。失敗時はGpuProbeStatus 8としてGPU_CC/CXの操作前に戻る。ファイルのソース用poolは別管理で、SQEを専用バッファへコピーした後はKeepCx時でも解放できる。

| 用途 | IOVA | 確保・mapサイズ | SMMU属性 | 初期化 |
|---|---|---|---|---|
| SQE | 0x70000000 | 0xA000（40KB） | READのみ、GPU読み出し専用 | file[4..40495]の40,492バイトをコピーし、末尾468バイトを0 |
| リング | 0x70010000 | 0x8000（32KB） | READ/WRITE | 全0 |
| RPTR影 | 0x70020000 | 0x1000（1ページ） | READ/WRITE/PRIVILEGED | 全0、先頭4バイトを影として使う |

今回は既存のEpiSmmuMapと整合させ、CPUとSMMUの両方をNormal non-cacheableとしている（LinuxのWCを新規導入しない）。物理メモリは既存と同じく連続・非ページ・36ビット未満。IOVAは4GB未満で、GmuPlanの全領域と3領域の追加前に重複検査する。既存領域に包含される場合も使い回さず拒否する。3領域はGMUと同じ所有リストに入り、部分的な確保/map失敗は通常のcleanupで取り消す。SMMU Disable失敗やGX OFF確認失敗では解放せず、成功時だけSMMUから外して解放する。

**レジスタ：** メモリとGPUストリームは既存のSMMU Enableより前に準備する。stage F成功後、OOB解除前にSQE_BASE lo/hi、RB_BASE lo/hi、RB_CNTL=0x20C、RB_RPTR_ADDR lo/hiの順に7個を設定する。全元値を先に読み、各アクセス前にbreadcrumb保存・flushとGX確認を行う。要求値の上位DWORDはすべて0。読み戻しは診断専用で、不一致だけでは止めない。前段未完了なら書かずReason 8を残す。CPは起動しない。元値の復元は行わず、GX OFF後にメモリを片付ける。

**診断：** `GpuGmuG1`はREG_BINARY・196バイト（49 DWORD）：`{Requested, MemoryStatus, RegisterStatus, Reason, Count, Gdscr, GxHm, SqeBytes, SqeFirst, SqeLast, Regions[3][6], Before[7], Value[7], After[7]}`。Regionsは上記SQE・リング・RPTRの順に `{Iova, PaddedSize, SmmuFlags, PhysLow, PhysHigh, Mapped}`。Mappedは解放前のスナップショットであり、成功終了後も割り当てが残る意味ではない。Countは完了したレジスタ書き込み数（最大7）、Reasonは0〜6が従来と同じ、8は前段未完了。NTSTATUSの未試行はSTATUS_NOT_FOUND、未読値は0xFFFFFFFF。SQEのコピー後にバイト数と最初/最後のDWORDも保存する。メモリとIOVAの準備不成立に結果コード14（EPI_GMU_E_GPU_MEMORY）を追加した。確保失敗3、map失敗4、SMMU Enable失敗5、レジスタ設定だけの失敗13、後片付け失敗8は既存の扱いに従う。

`GpuSmmuGpuStreams`はREG_BINARY・36バイト：`{Configured, SmrOriginal, S2crOriginal, SmrReadback, S2crReadback, SmrDisabled, SmrRestored, S2crRestored, RestoreStatus}`。SMR1/S2CR1の元値、設定・無効化・復元の生値を記録する。RestoreStatusはGPUストリームを含むDisable全体のNTSTATUSで、未試行はSTATUS_NOT_FOUND、未読値は0xFFFFFFFF。G1診断はmap完了時、cleanup/keep、Disable直後に保存する。

| breadcrumb | 内容 |
|---|---|
| 0x420 | SQEファイル読み込み前 |
| 0xC00 | G-1ファイル/IOVA計画 |
| 0xC01 | SQEコピー前 |
| 0xC10〜0xC16 | CP 7レジスタ元値読み取り前 |
| 0xC20〜0xC26 | CP 7レジスタ書き込み・即時読み戻し |
| 0x550 / 0x551 | GPU S2CR1設定 / SMR1有効化 |
| 0x552 / 0x553 / 0x554 | GPU SMR1無効化 / S2CR1復元 / SMR1元値復元 |

ホスト試験に、GPU用AP属性、SMRのID/maskと元値復元、GPU無効化・復元失敗時の保持、GPU有効化失敗時のrollback、IOVA衝突とファイル長/先頭の拒否、SQEの4バイト除外と末尾ゼロ、リング/影のゼロ、7書き込みの順序と不一致無視、breadcrumb停止、各確保とGPU map失敗時の解放、Disable失敗時に3バッファを保持するケースを追加した。試験・版番号変更・ビルド・署名・配置・実機実行は未実施。

#### 9.20.9 結果（v59）

**結果（2026-11-13、v34-akat、Epinephrine v59 / 20.0.2.59、`EpiGpuProbe=0x3FFE80`、10:18 の再起動後）：SMMU の Enable で停止。安全に後片付けまで通った** [P]。

- 全体：
  - `GpuGmuStatus=5`（EpiSmmuEnable の失敗）、NtStatus 0xC0000185（読み戻しの不一致）。
  - KeepCx 0。`GpuGmuDisableStatus=0`。`GpuCxStatus=16`（GMU の試験が成功しなかったときの値）。
  - GMU の CM3 は動かしていない。GX も ON にしていないので、stage F と G-1 のレジスタの段階には届いていない（stage F は Reason 1、G-1 の RegisterStatus は 0xC0000225、Before／After は未読の 0xFFFFFFFF）。
- メモリの準備は成功した：
  - MemoryStatus 0。SqeBytes 40492、SqeFirst 0x016DC094（ファイルの 2 dword 目）、SqeLast 0x0000008E。
  - 3 つの領域は、どれも確保して SMMU に張れた：

    | IOVA | 大きさ | flags | 物理アドレス |
    |---|---|---|---|
    | 0x70000000 | 0xA000 | 1（R） | 0x27FF9A000 |
    | 0x70010000 | 0x8000 | 3（RW） | 0x27FF92000 |
    | 0x70020000 | 0x1000 | 7（RW、特権） | 0x27FFE7000 |

- **止まった場所：** `GpuSmmuBadWrite` = step 0x551、オフセット 0x804（SMR1）、書いた値 0x84010000、**読み戻し 0**。
  - SMR1 への書き込みが受け付けられなかった。
- `GpuSmmuGpuStreams`：
  - SMR1 の元の値は 0。S2CR1 の元の値は 0x3F228BFF。
  - S2CR1 への 0 の書き込みは受け付けられた（読み戻し 0）。
  - Disable で SMR1 は 0、S2CR1 は 0x3F228BFF に戻った。RestoreStatus 0。
- 解釈：
  - SMR0 の 0x84000005（ID 5、mask 0x400）は、v30 以降ずっと書けている [P]。この値は DT の GMU の `iommus = <&adreno_smmu 5 0x400>` と同じ。
  - 今回の SMR1 は ID 0、mask 0x401 で、DT の GPU の 2 項目（`0 0x400` と `1 0x400`）を 1 本にまとめた値。DT にそのままの組はない。
  - SMMU の書き込みはハイパーバイザが検査しており、許可された（ID, mask）の組だけを通している可能性がある [U]。
- 次の候補（文章だけ。実装はユーザー）：
  - DT のとおりに、ID ごとに 1 本ずつ SMR を使う。SMR1 = 0x84000000（ID 0、mask 0x400）、SMR2 = 0x84000001（ID 1、mask 0x400）。S2CR1 と S2CR2 は CB0 に向ける。
  - これも通らない場合は、SMR の番号（index）が制限されている可能性もある。そのときは、SMR に書いて読み戻すだけの独立した試験（GMU も GX も動かさない、§9.5 の 0x20 と同じ形）で、ID と mask の組と index を 1 つずつ確かめる。

#### 9.20.10 GPUストリームをDTの2本へ分割（実機未実行）

v59のSMR1読み戻し不一致を受け、GPU用SMRを結合しない形に変更した。SMR1（byte offset 0x804）はID 0／mask 0x400、値0x84000000、SMR2（0x808）はID 1／mask 0x400、値0x84000001とする。S2CR1（0xC04）とS2CR2（0xC08）はどちらも0でCB0へ向ける。GMUのSMR0=0x84000005、GPUメモリのIOVA・属性・コピー、G-1の7レジスタ設定、プローブ指定0x3FFE80は変更していない。ハイパーバイザによる組やindexの制約が原因かどうかは、引き続き未確認。

Enable時には追加2組の元値をすべて保存し、S2CR1→S2CR2→既存のTLB同期・CB0/GMU有効化→SMR1→SMR2の順に進む。途中で失敗した場合は従来どおりDisableでrollbackする。DisableではGPU用SMR1/2の無効化を両方試み、1本でも確認に失敗したらCB0には進まず、ctx・テーブル・データ・CXを保持する。両方の無効化成功後はGMU SMR無効化→CB0停止→TLB同期→S2CR1/2と既存設定の復元へ進む。S2CRの読み戻し不一致があってももう一方の復元と既存の設定復元を試みる。すべて成功した場合だけ保存したSMR1/2へ戻して所有権を解放する。最初のWrite不一致の記録と、失敗時のKeepCx規則は維持する。

`GpuSmmuGpuStreams`（REG_BINARY）は36バイトから**64バイト（16 DWORD）**へ変更した。形式は `{Configured, SmrOriginal[2], S2crOriginal[2], SmrReadback[2], S2crReadback[2], SmrDisabled[2], SmrRestored[2], S2crRestored[2], RestoreStatus}`。各配列の[0]はindex 1、[1]はindex 2。Configured=1はこの2本を有効にする指定。未読値0xFFFFFFFF、未試行RestoreStatus=STATUS_NOT_FOUND、RestoreStatusはDisable全体の結果という扱いは従来どおり。GpuGmuG1の196バイトとGpuSmmuDisableWritesの11項目は変更しない。

| 操作 | index 1 のbreadcrumb | index 2 のbreadcrumb |
|---|---|---|
| S2CR設定（CB0へ） | 0x550 | 0x555 |
| SMR有効化 | 0x551 | 0x556 |
| SMR無効化 | 0x552 | 0x557 |
| S2CR元値復元 | 0x553 | 0x558 |
| SMR元値復元 | 0x554 | 0x559 |

ホスト試験を2本のID/maskとCB0経路の確認、相互・GMUとの非重複、両組の元値復元、各GPUストリームの無効化失敗時の保持、片方のS2CR復元不一致でも他方を試みること、S2CR1/2とSMR1/2の設定失敗時のrollbackに更新した。独立したSMR試験はまだ追加していない。試験・版番号変更・ビルド・署名・配置・実機実行は未実施。

#### 9.20.11 v60 実機結果（2026-11-13、0x3FFE80、GPU SMR 2本）

- 版 20.0.2.60（oem118）。端末は 10:30 に再起動してから実行した。机上試験では `smmu_test.cxx:142` の C4389 だけを直した（定数に `UL` を付けただけ）。
- **G-1 は最後まで成功した。**
  - EpiGpuProbeStep 0xFFFF、GpuGmuStatus 0、GpuGmuNtStatus 0、GpuSmmuBadWrite は 0 バイト。
  - GpuGmuKeepCx 0、GpuGmuDisableStatus 0、GpuCxStatus 0。デバイスは Started。
- `GpuSmmuGpuStreams`（64 B）：
  | 項目 | index 1 | index 2 |
  |---|---|---|
  | SMR 元の値 | 0 | 0 |
  | S2CR 元の値 | 0x3FAAABFF | 0x2AAE59FF |
  | SMR 読み戻し | **0x84000000** | **0x84000001** |
  | S2CR 読み戻し | 0 | 0 |
  | SMR 無効化後 | 0 | 0 |
  | SMR 復元 | 0 | 0 |
  | S2CR 復元 | 0x3FAAABFF | 0x2AAE59FF |
  - Configured 1、RestoreStatus 0。
  - SMR が無効な間の S2CR の元の値は起動ごとに変わる（v59 の S2CR1 は 0x3F228BFF）。意味のない残り値と見てよい [P]。
- 解釈：DT のとおりの（ID 0, mask 0x400）と（ID 1, mask 0x400）は受け付けられた。v59 で読み戻しが 0 になったのは、2 本をまとめた mask 0x401 の値だった。ハイパーバイザが DT の組だけを許しているという仮説と合う [P]。index 1 と 2 は使えた。
- `GpuGmuG1`（196 B）：
  - Requested 1、MemoryStatus 0、RegisterStatus 0、Reason 0、Count 7。
  - Gdscr 0xF8222800、GxHm 0。
  - SqeBytes 0x9E2C（40492）、SqeFirst 0x016DC094、SqeLast 0x8E。
  - 3 つの領域はすべて Mapped=1：
    | 領域 | IOVA | サイズ | 属性 | PA |
    |---|---|---|---|---|
    | SQE | 0x70000000 | 0xA000 | 1 | 0x2_7FFA1000 |
    | RB | 0x70010000 | 0x8000 | 3 | 0x2_7FF99000 |
    | RPTR | 0x70020000 | 0x1000 | 7 | 0x2_7FF98000 |
  - 7 個の CP レジスタ（SQE_INSTR_BASE lo/hi、RB_BASE lo/hi、RB_CNTL、RPTR_ADDR lo/hi）：
    - 書く前はすべて 0。
    - 書いた値は {0x70000000, 0, 0x70010000, 0, 0x20C, 0x70020000, 0}。
    - 読み戻しはすべて一致した。
- 次は G-2（§9.20.7）：CP_SQE_CNTL=1、ME_INIT 9 dword、WPTR=9、idle 待ち。仕様は文章だけで示し、実装はユーザーが行う。

#### 9.20.12 G-2の実装（実機未実行）

bit22 `EPI_GMU_PROBE_G2=0x400000` の拒否を解除し、G-1とその全前提を必要とする`EpiGpuProbe=0x7FFE80`を追加した。G-1のメモリ・7レジスタ設定成功後、同じOOB GPU_SETの解除前に実行する。前提不足はワンショット解除・flush後、ハードウェアアクセス前にstatus 6で拒否する。既存の`0x3FFE80`ではCPを動かさない。

CP起動前に、G-1の7個のAfterがValueと一致していること、3バッファが正しい属性でmap済みであること、RPTRの影とリング先頭9 DWORDとCP_RB_WPTRが0であることを確認する。G-1自体の読み戻しは従来どおり診断専用だが、G-2を指定した場合だけ実行前のベース設定確認に使う。不成立ならCPを起動せずReason 12を残す。GX用には既知の先頭ページと+0x2000の2枚だけを一時mapする。

CP_SQE_CNTL=1を書き、直後の読み戻しを保存する。続いてリング先頭に `{0x70C80008, 0x2F, 3, 0x20000000, 0, 0, 0, 0, 0}` をコピーし、メモリバリア後にCP_RB_WPTR=9を書く。SQEの読み戻しは診断専用。WPTRはメモリバリア後、GMU_AHB_FENCE_STATUS（GPU dword 0x23B13）のbit0を確認する。bit0が立つ間だけ、10 µs待ってGXを再確認してから同じWPTR=9を再送する。上限は200回の待ち（約2 ms、初回を含む書き込み最大201回）。bit0が消えなければReason 10 / STATUS_IO_TIMEOUTで止める。fence確認のハードウェア条件は[Linuxのfenced_writeとa6xx_flush](https://codebrowser.dev/linux/linux/drivers/gpu/drm/msm/adreno/a6xx_gpu.c.html#50)を事実として確認し、実装は既存プローブ用に新規記述した。

CPの完了待ちは100 µs間隔、最大10,000回（待ちの合計1秒）。各回でOOB/GXの前提を再確認し、RPTR影=9、RBBM_STATUSのbit0以外が0、RBBM_INT_0_STATUSのbit23=0、CX_BUSY_STATUSのbit23=0が同時に成立することを求める。最後の条件は[Linuxのa6xx_gmu_isidle](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/adreno/a6xx_gmu.c)の条件と同じ。ハング検出bit23が立てばReason 11 / STATUS_IO_DEVICE_ERRORで打ち切り、ほかのbusyが残る場合はReason 9 / STATUS_IO_TIMEOUTとする。fence/idleのループ内ではレジストリへの書き込みをしない。

完了・失敗時には、まだ同じOOB中かつGX確認が通る場合に限りCP_RB_RPTR、WPTR、CP_HW_FAULT、RBBM_STATUS、INT_0_STATUS、CX_BUSYとRPTR影を保存する。SMMUのFSR/FAR/FSYNRも読み、値は生の診断として残す。CP_HW_FAULTやFSRの値だけによる追加判定はしない。診断用breadcrumb/GX確認で後から失敗しても、先に失敗していれば元のStatus/Reasonを保持する。

G-2の結果にかかわらず、既存のOOB解除→GBIF halt→PREPARE_SLUMBER→CM3 reset→rpmh_stop→GX OFF/idle確認→SMMU Disableの順に進む。SQEを止める値3やRBBMソフトリセットは追加しない。GX OFFやSMMU Disableで止まった場合はSQE・リング・影を含むメモリとCXを保持し、CPが使い得るメモリを解放しない。G-2だけが失敗し、それ以外の後片付けが成功した場合は新しいstatus 15（EPI_GMU_E_CP）。従来の段階やslumberの失敗はstatus 13、teardown失敗は引き続きstatus 8 / KeepCxが優先する。zap、SECVID_TRUST_CNTL、割り込みマスク、CP_SET_SECURE_MODEは追加しない。

`GpuGmuG2`はREG_BINARY・140バイト（35 DWORD）：`{Requested, Attempted, Reason, Status, SqeWritten, WptrWrites, FenceStatus, Polls, ShadowBefore, ShadowAfter, SqeBefore, SqeAfter, WptrBefore, WptrAfter, Rptr, RbbmStatus, IntStatus, CpHwFault, CxBusy, Gdscr, GxHm, FaultStatus, Fsr, FarLow, FarHigh, Fsynr, Packet[9]}`。Attempted/SqeWrittenはSQE=1の書き込み直前に1。WptrWritesは実際に試みたWPTR書き込み回数。Pollsは100 µsのidle待ち回数で、未到達なら0xFFFFFFFF。Packetはコピー後にリングから保存した9 DWORD。Status/FaultStatusはNTSTATUS、未試行はSTATUS_NOT_FOUND、未読値は0xFFFFFFFF。Reason 0〜6は従来と同じ、8=G-1未完了、9=idle時間切れ、10=fence時間切れ、11=ハング検出、12=起動前のメモリ・ベース・初期ポインタ条件不成立。cleanup/keepの両経路で保存する。GpuGmuG1、GPUストリーム、既存HFI診断の形式は変更しない。

| breadcrumb | 内容 |
|---|---|
| 0xD00 | 起動前提確認・map前 |
| 0xD01 | 初期SQE/WPTR/影と空リングの確認 |
| 0xD02 | SQE=1の書き込み |
| 0xD03 | ME_INIT 9 DWORDコピー |
| 0xD04 | 最初のWPTR=9 |
| 0xD05 | fence確認・必要時のみWPTR再送 |
| 0xD06 | CP/GMU idle待ち |
| 0xD07 | 最終のGX診断読み取り |

shim/ホスト試験に、G-2だけでSQE/WPTR書き込みを許す仕組み、パケット・順序・正常完了、fenceによる再送と上限、RPTR/RBBM/GMUの各未完了条件、ハング検出、各breadcrumb失敗、元のエラーの保持、GX喪失後の診断中止、mapと起動前条件の不成立を追加した。全体の経路には、正常解放、CP時間切れ後の後片付け、G-1ベース不一致時に起動しないこと、GX OFF失敗・Disable失敗時のバッファ保持のケースを追加。ME_INITヘッダは§9.20.4のパリティ計算式との独立した計算で一致した。ホスト試験の実行・版番号変更・ビルド・署名・配置・実機実行は未実施。

#### 9.20.13 v61 実機結果（2026-11-13、0x7FFE80、G-2）

- 版 20.0.2.61（oem119）。端末は 11:01 に再起動してから実行した。
  - 机上試験の段階で直したのは、`GmuG2Start` の変数名 `far` → `faultAddr` だけ（`far` は Windows ヘッダーのマクロで、ビルドエラーになった）。処理は変えていない。
- **CP が起動し、ME_INIT を処理して idle になった。**
  - EpiGpuProbeStep 0xFFFF、GpuGmuStatus 0、GpuGmuNtStatus 0。
  - KeepCx 0、DisableStatus 0、CxStatus 0、FaultStatus 0。デバイスは Started。
- `GpuGmuG2`（140 B）：
  | 項目 | 値 |
  |---|---|
  | Requested / Attempted / Reason / Status | 1 / 1 / 0 / 0 |
  | SqeWritten / WptrWrites | 1 / 1（fence の再送なし） |
  | FenceStatus | 0 |
  | Polls | **0**（最初の 1 回目で idle） |
  | Shadow 前 → 後 | 0 → **9** |
  | SQE_CNTL 前 → 後 | 0 → 1 |
  | WPTR 前 → 後 | 0 → 9 |
  | RPTR（0x806） | 9 |
  | RBBM_STATUS | 0x1（bit0 CP_AHB_BUSY_CX_MASTER のみ） |
  | INT0_STATUS | 0（hang 検出なし） |
  | CP_HW_FAULT | 0 |
  | CX_BUSY（0x23B0C） | 0x71000000（bit23 GPUBUSYIGNAHB は 0） |
  | GX GDSCR / GxHm | 0xF8222800 / 0 |
  | Packet | {0x70C80008, 0x2F, 3, 0x20000000, 0, 0, 0, 0, 0}（書いたとおり） |
  - FSR は 0x400。これは FORMAT フィールドだけで、フォルトのビットは立っていない。FAR 0x1F634_67E73FD7 と FSYNR 0xF001B は以前の残り値 [P]（§9.10 以降と同じ見方）。
- G-1 部分は v60 と同じ値だった。SMR1/2 は再び受け付けられ、後片付けで元に戻った。
  - S2CR の残り値は今回も起動ごとに違っていた（0x3FAA8BFF、0x2ACE59FF）。
- 意味：
  - SQE のマイクロコードは、SMMU 経由で IOVA 0x70000000 から読み込まれて動いた。
  - CP は ring（0x70010000）から ME_INIT を取り出した。
  - CP は RPTR の shadow（0x70020000、特権バッファ）へ書き戻した。
  - Linux の `a6xx_cp_init` → `a6xx_idle` に当たるところまで、Windows 上で届いた。
- まだ残っていること：
  - zap shader と SECVID_TRUST_CNTL（§9.20.5）。0xF400 には触れない方針は変えていない。
  - zap なしでは GPU は secure mode から抜けられない [P]。そのため、次の段階で何ができるかは別に調べる必要がある。

### 9.21 cp_init の後（zap なしで何ができるか）

#### 9.21.1 Linux の流れ（cp_init の後）[L]

1. `a6xx_zap_shader_init` → `adreno_zap_shader_load(gpu, GPU_PAS_ID)`。TZ の PAS に zap を読み込ませる。`static bool loaded` で、読み込みは最初の 1 回だけ。
2. 成功したら、リングで `CP_SET_SECURE_MODE`（0x70E60001、本体 0）を送り、`a6xx_idle` を待つ。
3. zap が DT にない（-ENODEV）ときだけ、`RBBM_SECVID_TRUST_CNTL`（0xF400）= 0 を直接書く。
4. その後は通常の投入（`a6xx_submit`）になる。fence は次の 2 つで返す：
   - `PKT4 CP_SCRATCH(2)` に書く。
   - `CP_EVENT_WRITE(CACHE_FLUSH_TS | IRQ)` でメモリに書く。

#### 9.21.2 いまわかっていること

- G-2（v61）は secure mode のまま動いた。
  - 読み出し：SQE の命令と ring は SMMU 経由で読めた。
  - 書き込み：RPTR shadow（特権バッファ）には書けた。
- secure mode が何を制限するのかは、Linux のソースには書かれていない [U]。
  - KGSL の考え方では、secure mode 中の GPU は secure でない（non-secure）メモリへ書けない（保護されたコンテンツを漏らさないため）とされている [U]。
  - しかし RPTR shadow には書けた。shadow の書き込みは特別扱いの可能性もある [U]。
- したがって、**ふつうの CP の書き込みが secure mode で通るかを、まず実機で確かめる**のがいちばん安くて安全な次の一歩、と考える [I]。

#### 9.21.3 zap を入れる手段（整理）

| 手段 | 状態 |
|---|---|
| Windows から SCM の PAS を呼ぶ | qcscm は軽々しく戻さない方針。使わない |
| `RBBM_SECVID_TRUST_CNTL`（0xF400）を直接書く | 禁止（§9.20.5）。読みもしない |
| UEFI（Mu）の段階で zap を読み込む | 未調査 [U]。Qualcomm の UEFI に PIL／SCM のプロトコルがあるか、Mu-spacewar に入っているかを別に調べる |
| secure mode のまま進む | G-3 で、何が動くかを確かめる |

#### 9.21.4 G-3 の提案（bit23、0xFFFE80）

- G-2 が成功した後、同じ OOB の中で続けて行う。ME_INIT（dword 0〜8）の後ろに、パケットを足す。
- 使うバッファ：
  - 新しいメモリは確保しない。SMMU の変更も不要。
  - ring（IOVA 0x70010000、32 KB、RW、非特権）の **オフセット 0x7000（IOVA 0x70017000）** を、データ領域として借りる。
  - ring が使うのは先頭の 20 dword だけなので、重ならない。
- 準備：
  - データ領域の先頭 4 dword に、目印として 0xFFFFFFFF を書いておく（CPU から書く。メモリバリアを入れる）。
  - `CP_SCRATCH[2]`（0x885）の元の値を読んで記録する（期待値は 0）。
- ring の dword 9〜19：
  | dword | 値 | 意味 |
  |---|---|---|
  | 9 | 0x48088501 | `PKT4`：レジスタ 0x885（CP_SCRATCH[2]）に 1 dword |
  | 10 | 0xCAFE0001 | 書く値 |
  | 11 | 0x703D8003 | `CP_MEM_WRITE`（0x3D）、本体 3 dword |
  | 12、13 | 0x70017000、0 | 書き込み先 IOVA（下位、上位） |
  | 14 | 0xCAFE0002 | 書く値 |
  | 15 | 0x703E8003 | `CP_REG_TO_MEM`（0x3E）、本体 3 dword |
  | 16 | 0x00040885 | REG=0x885、CNT=1（bit18〜29）、64 ビットでない、加算しない |
  | 17、18 | 0x70017008、0 | 書き込み先 IOVA |
  | 19 | 0x70268000 | `CP_WAIT_FOR_IDLE`（0x26）、本体なし |
  - ヘッダは §9.20.4 の式で計算した。同じ式で ME_INIT（0x70C80008）と SET_SECURE_MODE（0x70E60001）が既知の値と一致することを確かめてある。
  - PKT4 = 0x40000000 | cnt | parity(cnt)<<7 | reg<<8 | parity(reg)<<27 [L]。
- WPTR を 9 → **20** にする（fenced write。G-2 と同じ再送の規則）。
- 待つ条件：G-2 と同じ 3 つ。ただし shadow の期待値は **20**。上限は 1 秒。
- 成功の判定（どれも読み戻しで確かめる）：
  - MMIO の `CP_SCRATCH[2]`（0x885）= 0xCAFE0001。PKT4 がレジスタに届いたことを示す。
  - データ[0]（0x70017000）= 0xCAFE0002。CP_MEM_WRITE で非特権メモリに書けたことを示す。
  - データ[2]（0x70017008）= 0xCAFE0001。レジスタからメモリへの複写が動いたことを示す。
  - データ[1] と データ[3] は 0xFFFFFFFF のまま。余計な書き込みがないことを示す。
- 失敗したときに記録するもの（読み出しは OOB の中で、GX の確認をしてから）：
  - shadow、`CP_RB_RPTR`（0x806）、WPTR
  - `CP_INTERRUPT_STATUS`（0x823）、`CP_PROTECT_STATUS`（0x824）、`CP_STATUS_1`（0x825）、`CP_HW_FAULT`（0x821）
  - `RBBM_STATUS`（0x210）、`RBBM_INT_0_STATUS`（0x201）。とくに bit1 CP_AHB_ERROR、bit9 CP_HW_ERROR、bit23 HANG_DETECT、bit24 UCHE_OOB_ACCESS
  - SMMU の FSR／FAR／FSYNR
  - データ領域の 4 dword
- 0x885 が CP_PROTECT の範囲に入っていないかについて：Linux の a660 の表では `0x800` から 0x82 個（0x800〜0x882）が読み書き禁止で、0x883 からの scratch はそのすぐ外にある [L]。stage E の表でも確かめた：CP_PROTECT[6]（0x856）= 0x82080800 は、base 0x800、個数 0x82（bit18〜30）、bit31 は読み出しも禁止。次の CP_PROTECT[7]（0x857）の base は 0x8A0。したがって 0x885 は保護されていない [P]。
- 結果の読み方：
  - 3 つとも成功した場合：secure mode でも、CP のふつうの書き込みは通る。
  - CP_MEM_WRITE だけ失敗し、FSR にフォルトがない場合：secure mode が非 secure メモリへの書き込みを止めている、という仮説に合う。
- 後片付けは G-2 と同じ。SQE は止めない（§9.20.6）。

#### 9.21.5 その後の候補（G-3 が通ってから）

- **G-3b：** `CP_EVENT_WRITE`（0x70460004、本体 {0x00000004（CACHE_FLUSH_TS、IRQ なし）, 0x70017010, 0, 0xCAFE0003}）。
  - CP だけでなく、パイプラインのイベントとキャッシュの flush を通る。Linux の fence と同じ経路。
  - G-3 よりも触れる範囲が広いので、別のビットに分けることを提案する。
- `CP_SET_SECURE_MODE 0` は、zap なしで送ると何が起きるかわからない [U]。当面は送らない。
- 描画（シェーダを動かす）は、zap の問題が解決するか、secure mode のままで何が動くかがはっきりしてから考える。

#### 9.21.6 G-3の実装（実機未実行）

bit23 `EPI_GMU_PROBE_G3=0x800000` を追加し、G-2とその全前提を必要とする`EpiGpuProbe=0xFFFE80`で実行する。G-2成功後、同じOOBを解除する前にG-3を続ける。前提不足はワンショット解除・flush後、ハードウェアアクセス前にstatus 6で拒否する。G-3b用の次ビット（bit24）は今回は予約扱いとして拒否する。G-2の140バイトの診断形式と、`0x7FFE80`までの実行内容は維持する。

リングとRPTR影はG-1のものを再利用し、追加のデータ用確保やSMMU mapはしない。既知のGPU先頭ページと+0x2000だけを一時mapする。開始時にリング/影のIOVA・属性・map済み状態、影とWPTRが9、リング先頭9 DWORDがME_INITのままであることを確認する。CP_SCRATCH[2]の元値を記録し、リング+0x7000の4 DWORDにCPUで0xFFFFFFFFを置く。§9.21.4の11 DWORDをring[9..19]にコピーしてメモリバリアを入れ、WPTR=20をfenced writeする。SQEは再起動しない。

fence再送はG-2と同じ200×10 µs、idle待ちは10000×100 µsを上限とする。RPTR影=20、RBBM_STATUSのbit0以外が0、RBBM_INT_0_STATUSのハングbit23が0、CX_BUSYのbit23が0を待つ。G-3ではRBBM_INTのCP_AHB_ERROR（bit1）、CP_HW_ERROR（bit9）、UCHE_OOB_ACCESS（bit24）もエラーとして打ち切り、Reason 14を残す。fence/idleのループ内ではレジストリを書かず、GXの確認は継続する。共通のfence/idle待ち関数は目標WPTRを引数にし、G-2は9、G-3は20を渡す。

結果はscratch=0xCAFE0001、data[0]=0xCAFE0002、data[2]=0xCAFE0001、data[1]/[3]=0xFFFFFFFFを個別に判定する。idleが成立してもいずれかが違えばReason 13 / STATUS_IO_DEVICE_ERROR。すでに時間切れやGX/breadcrumbエラーがあれば、その最初のStatus/Reasonを保持し、値の不一致で上書きしない。部分的に成功した項目はChecksと生値で区別できる。secure modeが原因かどうかは自動では判定しない。

終了時のGX診断は、scratch、CP_RB_RPTR、WPTR、CP_HW_FAULT、CP_INTERRUPT_STATUS、CP_PROTECT_STATUS、CP_STATUS_1、RBBM_STATUS、RBBM_INT_0_STATUSを1つずつ、各breadcrumbの保存・flushとGX確認の後に読む。途中で確認に失敗したら残りのGXレジスタは読まない。RAMの4 DWORDとRPTR影、CX_BUSY、SMMUのFSR/FAR/FSYNRは別に記録する。FSR等は生値の診断であり、その値だけでsecure modeやフォルトを断定しない。

診断 `GpuGmuG3` はREG_BINARY・244バイト（61 DWORD）：`{Cp, ScratchBefore, ScratchAfter, DataBefore[4], DataAfter[4], Packet[11], CpInterrupt, CpProtect, CpStatus1, Checks, Prepared}`。先頭Cpは既存のGpuGmuG2と同じ140バイトの形式だが、G-3単独の進行を表す。Cp.Requested=1、Cp.AttemptedはWPTR=20の書き込み直前に1、Cp.WptrWritesは20の書き込み回数。SQEを起動し直さないのでCp.SqeWritten=0、SqeBefore/AfterとCp.Packet[9]は未読0xFFFFFFFFのまま。追加パケットは外側のPacket[11]へコピー後のリングから保存する。

PreparedはCPUの目印とパケットのコピー・バリアが完了すると1。DataBeforeはコマンド実行前の4個の目印（0xFFFFFFFF）、DataAfterは読み出した生値。Checksはbit0=scratch一致、bit1=data[0]一致、bit2=data[2]一致、bit3=data[1]保持、bit4=data[3]保持で、成功時は0x1F。Prepared=0ではChecksは0のまま。Cp.Reasonの0〜12はG-2と同じ、13=結果不一致、14=上記CP/UCHEエラー割り込み。Status類の未試行はSTATUS_NOT_FOUND、未読値は0xFFFFFFFF。G-2のGpuGmuG2は別途そのまま保存し、G-3診断もcleanup/keepの両経路で保存する。

| breadcrumb | 内容 |
|---|---|
| 0xE00 | 前提確認・map前 |
| 0xE01 | scratch元値・影/WPTR・ME_INITの確認 |
| 0xE02 | 4個の目印と11 DWORDのコピー |
| 0xE03 | WPTR=20 |
| 0xE04 | fence確認・再送 |
| 0xE05 | idle待ち |
| 0xE10〜0xE18 | 上記9個のGX診断を順に読み取る前 |

後片付けはG-2と同じで、結果にかかわらずOOB解除・バスhalt・slumber・GX OFF確認へ進む。GX OFFやSMMU Disableで失敗したらメモリとCXを保持する。G-3だけの失敗で安全に後片付けできれば既存のCPエラーstatus 15を使い、teardownの失敗はstatus 8 / KeepCxが優先する。0xF400は読み書きとも行わず、SCM/PAS、CP_SET_SECURE_MODE、CP_EVENT_WRITE、SQEの停止、割り込みマスクは追加しない。

shim/ホスト試験に、11 DWORDの実行モデル、5個の結果確認と各項目の失敗、fence再送・時間切れ、RPTR/RBBM/GMUの未完了、エラー割り込み、各breadcrumbとGX喪失時の停止、最初のReasonの保持、追加SMMU mapなし、全体の正常終了とG-2失敗時のG-3不実行、後片付け失敗時のバッファ保持を追加した。11 DWORDの一致と、PKT4/PKT7のヘッダ（既知のME_INIT/SET_SECURE_MODEを含む）は独立したパリティ計算で確認した。ホスト試験の実行・版番号変更・ビルド・署名・配置・実機実行は未実施。

#### 9.21.7 v62 実機結果（2026-11-13、0xFFFE80、G-3）

- 実行条件：版 20.0.2.62（oem120）。端末を 11:52 に再起動してから実行した。
- **3 つの書き込みはすべて成功した。Checks は 0x1F。**
  - EpiGpuProbeStep は 0xFFFF、GpuGmuStatus は 0、GpuGmuNtStatus は 0 だった。
  - KeepCx、DisableStatus、CxStatus、FaultStatus もすべて 0 だった。デバイスは Started のまま。
- `GpuGmuG3`（244 B）の中身：
  | 項目 | 値 |
  |---|---|
  | Cp：Attempted／Reason／Status | 1／0／0 |
  | WptrWrites／FenceStatus／Polls | 1／0／**0**（idle 待ちの 1 回目で idle になった） |
  | shadow の前→後 | 9 → **20** |
  | WPTR の前→後、RPTR（0x806） | 9 → 20、20 |
  | RBBM_STATUS／INT0／CP_HW_FAULT | 0x1／0／0 |
  | CX_BUSY | 0x71000000（bit23 は 0） |
  | CP_INTERRUPT_STATUS／CP_PROTECT_STATUS／CP_STATUS_1 | 0／0／0 |
  | CP_SCRATCH[2] の前→後 | 0 → **0xCAFE0001** |
  | データの前 | {FFFFFFFF ×4} |
  | データの後 | {**CAFE0002**, FFFFFFFF, **CAFE0001**, FFFFFFFF} |
  | Packet（ring[9..19]） | §9.21.4 の値と一致 |
  - FSR は 0x400 だった。これは FORMAT の値で、フォルトは起きていない。FAR と FSYNR は前の値が残っているだけと見ている [P]。
- G-2 の部分（`GpuGmuG2`）は v61 と同じ値だった。SMR1 と SMR2 もまた受け付けられ、後片付けで元の値に戻った。
- 意味：
  - zap を入れず secure mode のままでも、CP の書き込みは 3 種類とも通った。
    - PKT4 によるレジスタへの書き込み。
    - `CP_MEM_WRITE` による非特権の非 secure メモリへの書き込み。
    - `CP_REG_TO_MEM` によるレジスタからメモリへの複写。
  - 余計な場所への書き込みもなかった（隣の 2 dword は目印の値のまま）。
  - §9.21.2 の「secure mode 中は非 secure メモリへ書けない」という仮説は、**少なくとも CP の直接の書き込みには当てはまらない** [P]。
- 次の候補（§9.21.5）：G-3b（`CP_EVENT_WRITE` CACHE_FLUSH_TS で fence を書く）。パイプラインのイベントとキャッシュの flush を通る経路で確かめる。

#### 9.21.8 G-3bの実装（実機未実行）

bit24 `EPI_GMU_PROBE_G3B=0x1000000` の拒否を解除した。G-3とその全前提を必要とし、`EpiGpuProbe=0x1FFFE80`でG-3成功直後、同じOOBを解除する前に実行する。前提不足はワンショット解除・flush後、ハードウェアアクセス前にstatus 6で拒否する。G-3未完了ならReason 8でG-3bを飛ばす。`0xFFFE80`までの実行内容と既存の診断形式は維持する。

リングとRPTR影は従来の割り当てを使い、追加のバッファ確保とSMMU mapはしない。既知のGPU先頭ページと+0x2000だけを一時mapする。影とWPTRが20、リング先頭20 DWORDがME_INITとG-3のまま、データ[0..3]がG-3成功時の値であることを確認する。CP_SCRATCH[2]も元値を記録する。データ[4..5]にだけCPUで0xFFFFFFFFを置き、ring[20..24]へ `{0x70460004, 4, 0x70017010, 0, 0xCAFE0003}` をコピーしてメモリバリアを入れる。データ[0..3]と先頭20 DWORDは書き直さない。IRQのbit31は立てない。

WPTR=25をfenced writeし、G-2/G-3と共通の再送処理（200×10 µs）を使う。idle待ちも共通で、RPTR影=25、RBBM_STATUSのbit0以外が0、GMU CX_BUSYのbit23=0を、最大10000×100 µs待つ。RBBM_INT_0_STATUSのbit1/9/24はReason 14、ハングbit23はReason 11で打ち切る。待ちのループ内でレジストリは書かず、GX確認は継続する。

結果は、データ[4]=0xCAFE0003、データ[5]=0xFFFFFFFF、データ[0..3]が投入前から変わっていないことをすべて求める。不一致ならReason 13 / STATUS_IO_DEVICE_ERROR。時間切れやGX/breadcrumbの失敗が先にあれば、その最初のStatus/Reasonを保持する。診断はG-3と同じ9個のGXレジスタを1つずつbreadcrumb保存・flushとGX確認の後に読み、確認に失敗したら残りのGX読み取りを止める。RPTR影、CX_BUSY、SMMUのFSR/FAR/FSYNR、データ6 DWORDも保存する。SQEは起動し直さない。

追加診断 `GpuGmuG3b` はREG_BINARY・236バイト（59 DWORD）：`{Cp, ScratchBefore, ScratchAfter, DataBefore[6], DataAfter[6], Packet[5], CpInterrupt, CpProtect, CpStatus1, Checks, Prepared}`。先頭CpはGpuGmuG2と同じ140バイトで、G-3bだけの進行を表す。Cp.AttemptedはWPTR=25の直前に1、Cp.WptrWritesは25の書き込み回数、Cp.Pollsは100 µsの待ち回数。SQEを起動しないためCp.SqeWritten=0、SqeBefore/AfterとCp.Packet[9]は未読0xFFFFFFFF。Packet[5]はコピー後のリングから保存する。DataBefore[0..3]はG-3の結果、[4..5]はCPUが準備した目印。Preparedは目印とパケットのコピー・バリア完了後に1。

Checksのbit0〜3はそれぞれデータ[0..3]の保持、bit4はデータ[4]=0xCAFE0003、bit5はデータ[5]=0xFFFFFFFFを表し、成功値は0x3F。Prepared=0ならChecksは0のまま。ReasonとNTSTATUSの意味はG-3と同じで、未読値0xFFFFFFFF、未試行StatusはSTATUS_NOT_FOUND。cleanup/keepの両経路で保存する。

| breadcrumb | 内容 |
|---|---|
| 0xF00 | 前提確認・map前 |
| 0xF01 | scratch元値・影/WPTR・G-3のデータとパケット確認 |
| 0xF02 | データ[4..5]の目印と5 DWORDのコピー |
| 0xF03 | WPTR=25 |
| 0xF04 | fence確認・再送 |
| 0xF05 | idle待ち |
| 0xF10〜0xF18 | scratch、RPTR、WPTR、HW_FAULT、CP_INT、PROTECT、STATUS_1、RBBM、INT0の個別読み取り前 |

後片付けは従来と同じOOB解除・バスhalt・slumber・GX OFF/idle確認・SMMU Disableの順。G-3bだけが失敗して安全に後片付けできれば既存のstatus 15を使い、teardown失敗はstatus 8 / KeepCxで全バッファを保持する。CP_SET_SECURE_MODE、0xF400の読み書き、SCM/PAS、SQE停止、割り込みマスクの変更は追加しない。

shim/ホスト試験に、IRQなしイベントパケットとWPTR=25、先頭20 DWORDとG-3データの保持、イベント結果と目印の確認、結果6項目の個別失敗、再送と時間切れ、エラー割り込み、各breadcrumb失敗、GX喪失後の読み取り停止、最初のReasonの保持、mapと開始条件の失敗、G-3失敗時の不実行、正常解放とteardown失敗時の保持を追加した。5 DWORDの一致、独立したパリティ計算、IRQ bit31=0、リングとデータ領域の非重複・サイズ境界を静的に確認した。ホスト試験の実行・版番号変更・ビルド・署名・配置・実機実行は未実施。

#### 9.21.9 v63 実機結果（2026-11-13、0x1FFFE80、G-3b）

- 版 20.0.2.63（oem121）。端末は 12:11 に再起動してから実行した。
- **CACHE_FLUSH_TS で fence が書けた。Checks は 0x3F。**
  - EpiGpuProbeStep は 0xFFFF。GpuGmuStatus、GpuGmuNtStatus、KeepCx、DisableStatus、CxStatus、FaultStatus はどれも 0。デバイスは Started。
- `GpuGmuG3b`（236 B）の中身：
  | 項目 | 値 |
  |---|---|
  | Cp：Attempted／Reason／Status | 1／0／0 |
  | WptrWrites／FenceStatus／Polls | 1／0／**0** |
  | shadow の前→後 | 20 → **25** |
  | WPTR の前→後、RPTR | 20 → 25、25 |
  | RBBM_STATUS／INT0／CP_HW_FAULT | 0x1／0／0 |
  | CP_INTERRUPT／CP_PROTECT／CP_STATUS_1 | 0／0／0 |
  | scratch[2] の前／後 | 0xCAFE0001／0xCAFE0001 |
  | データの前 | {CAFE0002, FFFFFFFF, CAFE0001, FFFFFFFF, FFFFFFFF, FFFFFFFF} |
  | データの後 | {CAFE0002, FFFFFFFF, CAFE0001, FFFFFFFF, **CAFE0003**, FFFFFFFF} |
  | Packet（ring[20..24]） | {0x70460004, 4, 0x70017010, 0, 0xCAFE0003}（仕様と一致） |
  - FSR は 0x400 で、フォルトはない。
  - INT0 が 0 なのは、IRQ ビットを立てていないので CP_CACHE_FLUSH_TS（bit20）の割り込みが出ないため。予想どおり。
- G-3 の部分も前回と同じで、Checks は 0x1F だった。
- 意味：
  - Linux の fence と同じ経路が、zap も secure mode からの切り替えもなしで通った。CP のイベントがパイプラインを通り、キャッシュを flush してから、タイムスタンプを書く経路である。
  - IRQ ビットは立てていないので、割り込みの経路はまだ確かめていない。
- 次の候補 [I]：
  - CACHE_FLUSH_TS に IRQ を付ける。RBBM_INT_0_MASK の bit20 を立て、INT0_STATUS を polling で見る。ISR はまだつながない。
  - あるいは、IB（`CP_INDIRECT_BUFFER`）を 1 段使う。
  - 描画に進むのは、そのあと。

#### 9.21.10 G-3c の提案：IRQ 付き fence（bit25、0x3FFFE80）

**Linux の流れ [L]**
- `hw_init` の中で、cp_init より**前**に `RBBM_INT_0_MASK`（0x38）= `A6XX_INT_MASK` を書く。
  - `A6XX_INT_MASK` には次の 11 ビットが入っている：CP_AHB_ERROR（1）、ATB_ASYNCFIFO_OVERFLOW（6）、CP_HW_ERROR（9）、CP_IB2（13）、CP_IB1（14）、CP_RB（15）、CP_CACHE_FLUSH_TS（20）、ATB_BUS_OVERFLOW（22）、HANG_DETECT（23）、UCHE_OOB_ACCESS（24）、UCHE_TRAP_INTR（25）。
- `a6xx_irq` の処理：
  1. keepalive の投票をする。
  2. `RBBM_INT_0_STATUS`（0x201）を読む。
  3. 読んだ値をそのまま `RBBM_INT_CLEAR_CMD`（0x37）に書いて、割り込みを消す。
  4. bit20（CP_CACHE_FLUSH_TS）が立っていれば、`msm_gpu_retire` を呼ぶ。
- fence は `CP_EVENT_WRITE` に `CACHE_FLUSH_TS | IRQ`（dword 0 の bit31）を付けて送る。

**今回は割り込みのマスクを外さない。理由は次のとおり。**
- Epinephrine の割り込み資源は 3 本あり、どれもレベル割り込み（`Resources` では f0）。
- `DxgkDdiInterruptRoutine`（`bdd.cxx`）は INTF1 の割り込みしか自分のものとして受け取らず、それ以外では FALSE を返す。
- どの vector が GPU の割り込みなのかは、まだ確かめていない [U]。
- この状態で bit20 のマスクを外すと、GPU の割り込み線が立ったままになる。ISR は FALSE を返し続けるので、割り込みが止まらなくなるおそれがある [I]。
- そこで今回は、割り込み線を立てずに、割り込みの「元」が立つかどうかだけを確かめる。

**提案（bit25、G-3b の後に同じ OOB の中で行う）**
1. 準備：
   - データ[6]〜[7]（IOVA 0x70017018 と 0x7001701C）に、目印の 0xFFFFFFFF を書く。
   - 次の 3 つの元の値を読んで記録する：
     - `RBBM_INT_0_MASK`（0x38）
     - `RBBM_INT_0_STATUS`（0x201）
     - `GMU_RBBM_INT_UNMASKED_STATUS`（GMU の 0x23B15）
   - **MASK が 0 でなければ、ここで止める。** 新しい Reason を割り当てる。MASK には書き込まない。
2. ring の dword 25〜29：
   | dword | 値 | 意味 |
   |---|---|---|
   | 25 | 0x70460004 | `CP_EVENT_WRITE`、本体 4 dword |
   | 26 | **0x80000004** | CACHE_FLUSH_TS に IRQ（bit31）を付けたもの |
   | 27、28 | 0x70017018、0 | 書き込み先はデータ[6] |
   | 29 | 0xCAFE0004 | 書く値 |
3. WPTR を 25 から **30** に進める。fenced write と待ち方は G-3b と同じで、shadow が 30 になるのを待つ。
4. 割り込みの元を見る。idle になった後で、最大 1 ms（10 µs × 100 回）の間、次の 2 つを polling する：
   - `GMU_RBBM_INT_UNMASKED_STATUS`
   - `RBBM_INT_0_STATUS`
   - ループの中ではレジストリに書かない。
5. 後片付け：
   - `RBBM_INT_CLEAR_CMD`（0x37）に 1<<20 を書く。
   - その後に `RBBM_INT_0_STATUS` と UNMASKED_STATUS をもう一度読む。
   - MASK はもう一度読むだけで、書かない。
6. 成功の判定：
   - データ[6] = 0xCAFE0004。
   - データ[7] とデータ[0]〜[5] は変わっていない。
   - 次の 3 つは判定には使わず、記録だけにする：
     - UNMASKED_STATUS の bit20 が立ったかどうか
     - INT_0_STATUS の bit20 が立ったかどうか
     - CLEAR を書いた後に消えたかどうか
   - 理由：`GMU_RBBM_INT_UNMASKED_STATUS` の意味は、Linux のソースには定義しかなく、使い方が書かれていない [U]。名前から、マスクをかける前の RBBM 割り込みの状態と推測しているだけである [I]。
7. 記録するもの：
   - G-3b と同じ項目
   - MASK の前と後
   - STATUS と UNMASKED の前、polling で最初に bit20 が見えた回数、最後の値、CLEAR 後の値

**結果の読み方**
- UNMASKED の bit20 が立ち、CLEAR の後に消えた場合：割り込みの元は正しく動いている。次は ISR の準備に進める。
  - 準備 1：GPU の割り込みが 3 本のうちどの vector かを確かめる。
  - 準備 2：GX が ON のときだけ GPU のレジスタを読む ISR の設計を考える。
- どちらにも bit20 が出ない場合：EVENT_WRITE の IRQ ビットだけでは不足しているか、MASK が立っていないと STATUS に出ない作りになっている [U]。そのときは、ISR の準備をしてから MASK を外す試験を考える。

#### 9.21.11 G-3c の実装（実機未実行）

- bit25（`EPI_GMU_PROBE_G3C=0x2000000`、合計 `0x3FFFE80`）を追加した。G-3b とその前提が必要で、指定は既存と同じくワンショットで解除する。G-3b が成功した直後、同じ OOB の中でだけ実行する。以前のモードの動作と診断 ABI は変えていない。
- MASK / STATUS / UNMASKED を先に記録する。MASK が非0なら Reason=15、`STATUS_INVALID_DEVICE_STATE` で停止し、CPU の目印の準備、WPTR、CLEAR のいずれも書かない。投入直前と fenced write の再送直前にも MASK=0 を確認する。MASK は全経路で読むだけで、ISR も変更していない。
- ring[25..29] に `{0x70460004,0x80000004,0x70017018,0,0xCAFE0004}` を追加する。データ[6..7] の目印を準備し、WPTR=30、従来の fence 待ちと idle 待ちを行う。旧コマンドとデータ[0..5] は書き換えない。
- idle のあと、10 µs 間隔で最大100回待つ（初回を含む読み取りは最大101回）。STATUS と UNMASKED の bit20 の初出と最後の値を記録する。両方の初出を記録したら早期終了する。ループ内ではレジストリに書かない。bit20 が見えなかったことは失敗にしない。
- WPTR を一度でも書いた場合は、失敗経路でも GX が安全に触れる状態なら CLEAR に bit20 **だけ**を書く。CLEAR の breadcrumb 保存に失敗しても、この解除は試みる。GX の前提が崩れた場合は書かない。STATUS / UNMASKED / MASK を再記録する。bit20 が消えたかは判定に使わない。
- 成功にはデータ[0..5] 不変、[6]=`0xCAFE0004`、[7]=`0xFFFFFFFF`（Checks=`0xFF`）を求める。エラー割り込み、hang、GX の前提、breadcrumb、map、fence / idle の時間切れは従来と同様に失敗とし、最初の Reason を保持する。安全に片付いた CP 試験の失敗は GMU status=15、片付けの失敗は従来どおり status=8 / KeepCx となる。OOB 解除、slumber、reset と復元の順番は変えていない。

診断 `GpuGmuG3c` は REG_BINARY、304バイト（ULONG 76個）。未記録は `0xFFFFFFFF`。要求したが前段が失敗した場合は Cp.Reason=8、Cp.Status=`STATUS_INVALID_DEVICE_STATE`。

```text
{ Cp (既存 GpuGmuG2 と同じ140バイト),
  ScratchBefore, ScratchAfter, DataBefore[8], DataAfter[8], Packet[5],
  CpInterrupt, CpProtect, CpStatus1, Checks, Prepared,
  MaskBefore, MaskAtSubmit, MaskAfter, StatusBefore, UnmaskedBefore, IrqPolls,
  StatusFirst, UnmaskedFirst, StatusLast, UnmaskedLast,
  ClearAttempted, StatusAfterClear, UnmaskedAfterClear }
```

- DataBefore[0..5] は G-3b の出力、[6..7] は CPU が準備した目印。Checks の bit0..5 は旧データ不変、bit6 は新しい値、bit7 は目印不変を表す。
- MaskAtSubmit は最後の投入／再送前の読み取り値。StatusFirst / UnmaskedFirst は10 µsの待ち回数（0..100）、一度も見えなければ `0xFFFFFFFF`。IrqPolls も待ち回数。
- Cp の SqeWritten=0。SQE は再起動しないため SqeBefore / SqeAfter と Cp.Packet[9] は未使用。追加の Packet[5] が今回のイベント。ClearAttempted / Prepared の初期値は0。

| breadcrumb | 内容 |
|---|---|
| 0x1000 | 前提確認、既存の2ページを map |
| 0x1001〜0x1003 | 元の MASK、STATUS、UNMASKED |
| 0x1004 | G-3b のデータ、WPTR / shadow=25、旧コマンドの確認 |
| 0x1005 | 目印と追加パケットの準備 |
| 0x1006 | MASK 再確認、WPTR=30 |
| 0x1007 / 0x1008 | fence 待ち / idle 待ち |
| 0x1009 | IRQ の元を観察 |
| 0x100A | CLEAR bit20（GX が安全なときだけ） |
| 0x100B〜0x100D | CLEAR 後の STATUS、UNMASKED、MASK |
| 0x1010〜0x1018 | scratch、RPTR、WPTR、HW_FAULT、CP_INT、PROTECT、STATUS_1、RBBM、INT0 |

shim とホスト試験ケースには、正常完了、MASK 非0／投入・再送前の変更、IRQ の元の片方／両方／不出現／遅延、CLEAR 後の残留、旧データ破壊、fence / idle の時間切れ、エラー割り込み、breadcrumb / map / GX の失敗、最初の Reason の保持、前段の失敗、KeepCx 時のメモリ保持を追加した。shim は MASK への書き込みを禁止し、CLEAR は bit20 だけを受け付ける。テスト、ビルド、配置、実機実行はまだ行っていない。

#### 9.21.12 v64 実機結果（2026-11-13、0x3FFFE80、G-3c）

- 実行条件：版 20.0.2.64（oem122）。端末を 12:45 に再起動してから実行した。
- **結果：IRQ 付きの fence も書けた（Checks 0xFF）。割り込みの元（bit20）は、マスクを外す前の状態のところにだけ立った。**
  - EpiGpuProbeStep は 0xFFFF だった。GpuGmuStatus、NtStatus、KeepCx、DisableStatus、CxStatus、FaultStatus はすべて 0。デバイスは Started のまま。
  - 前段の確認も通っている。G-3 は Checks 0x1F、G-3b は 0x3F。
- `GpuGmuG3c`（304 B）：
  | 項目 | 値 |
  |---|---|
  | Cp：Attempted／Reason／Status | 1／0／0 |
  | shadow／WPTR／RPTR | 25 → **30**／30／30 |
  | RBBM_STATUS／INT0／CP_HW_FAULT／CP_INT／PROTECT／STATUS_1 | 0x1／0／0／0／0／0 |
  | データ[6]／[7] | **0xCAFE0004**／0xFFFFFFFF |
  | データ[0..5] | G-3b の後と同じ |
  | Packet | {0x70460004, 0x80000004, 0x70017018, 0, 0xCAFE0004}（仕様と一致） |
  | MASK：前／投入時／後 | 0／0／0（一度も書いていない） |
  | INT_0_STATUS：前／観察中の最後／CLEAR 後 | 0／0／0（StatusFirst は「見えず」） |
  | UNMASKED_STATUS：前 | **0x00000001**（bit0 RBBM_GPU_IDLE だけ） |
  | UNMASKED_STATUS：観察中 | 1 回目（idle になった直後）から **0x00100001**（bit20 が立った） |
  | UNMASKED_STATUS：CLEAR 後 | **0x00000001**（bit20 だけ消えた） |
  | IrqPolls | 100（2 つとも見えるまで回す作りなので、STATUS 側が出ずに上限まで回った） |
  - FSR は 0x400 で、フォルトはない。
- わかったこと：
  - `GMU_RBBM_INT_UNMASKED_STATUS`（0x23B15）は、マスクをかける前の RBBM 割り込みの状態である [P]。
    - bit20 は、IRQ ビットを付けた CACHE_FLUSH_TS で立った。
    - G-3b（IRQ ビットなし）の後でも、前の値は 0x1 だった。つまり IRQ ビットがないときは立たない。
    - `RBBM_INT_CLEAR_CMD`（0x37）に 1<<20 を書くと消えた。
  - `RBBM_INT_0_STATUS`（0x201）は、マスクをかけた後の状態である [P]。MASK が 0 のままなので、0 のままだった。マスクが 0 なので、割り込みの線も立っていない [I]。
  - Linux の `a6xx_irq` の処理（STATUS を読んで、CLEAR_CMD に書く）が前提にしている仕組みを、割り込みの線を立てずに確かめられた。
- 次に割り込みを本当に使うには、次の準備が必要である [I]：
  1. GPU の割り込みが、3 本のうちどの vector かを確かめる（DSDT の `GPU0._CRS` の順番と、`Resources` の vector の対応）。
  2. ISR の設計。GX が OFF のときに GPU のレジスタを読まないこと。どの割り込みかは MessageNumber か、別の手段で見分けること。

#### 9.21.13 G-4 の提案：IB 1 段（bit26、0x7FFFE80）

**Linux の投入の形 [L]（`a6xx_submit`）**
- `a6xx_set_pagetable` → 統計用の `CP_REG_TO_MEM` → `CP_EVENT_WRITE`（PC_CCU_INVALIDATE_DEPTH／COLOR）の順に出す。
- コマンドの数だけ `CP_INDIRECT_BUFFER`（opcode 0x3F、本体 3 dword）を出す。
  - 本体は {IB の IOVA の下位, 上位, `IB_SIZE`（dword 数、bit0〜19）}。
- 最後に `PKT4 CP_SCRATCH(2)` = seqno と、`CP_EVENT_WRITE`（CACHE_FLUSH_TS | IRQ）→ fence を出す。
- 今回は、ページテーブルの切り替え、統計、CCU の invalidate は入れない。IB を 1 つ呼ぶだけにする。

**メモリ（新しい確保と SMMU の変更はしない）**
- IB は ring の **オフセット 0x6000（IOVA 0x70016000）** に置く。
- データは今までと同じ ring+0x7000 の [8]〜[11]（IOVA 0x70017020〜0x7001702C）を使う。

**IB の中身（0x70016000 から 6 dword、CPU が書く）**
| dword | 値 | 意味 |
|---|---|---|
| 0 | 0x48088601 | `PKT4`：0x886（CP_SCRATCH[3]）に 1 dword |
| 1 | 0xCAFE0005 | 書く値 |
| 2 | 0x703D8003 | `CP_MEM_WRITE`、本体 3 dword |
| 3、4 | 0x70017020、0 | 書き込み先はデータ[8] |
| 5 | 0xCAFE0006 | 書く値 |

**ring の dword 30〜38**
| dword | 値 | 意味 |
|---|---|---|
| 30 | **0x70BF8003** | `CP_INDIRECT_BUFFER`（0x3F）、本体 3 dword |
| 31、32 | 0x70016000、0 | IB の IOVA |
| 33 | 6 | IB_SIZE（dword） |
| 34 | 0x70460004 | `CP_EVENT_WRITE`、本体 4 dword |
| 35 | 0x00000004 | CACHE_FLUSH_TS。IRQ は付けない（MASK は 0 のまま） |
| 36、37 | 0x70017024、0 | 書き込み先はデータ[9] |
| 38 | 0xCAFE0007 | 書く値 |

- ヘッダは §9.20.4 の式で計算した。PKT4 0x885 の値（0x48088501）が、G-3 で実機で動いた値と一致することも確かめた。
- WPTR を 30 から **39** に進める。fenced write と、idle を待つ条件は G-3c と同じ（shadow が 39、上限 1 秒、エラー割り込みで止める）。
- 準備：
  - データ[8]〜[11] に目印として 0xFFFFFFFF を書く。
  - IB を書いた後にメモリバリアを入れる。
  - `CP_SCRATCH[3]`（0x886）の元の値を読む。
  - 前の段階が終わった状態かを確かめる：shadow と WPTR が 30、ring[0..29] とデータ[0..7] が期待どおり。

**成功の判定**
| ビット | 条件 | わかること |
|---|---|---|
| 0 | `CP_SCRATCH[3]` = 0xCAFE0005 | IB の中の PKT4 が動いた |
| 1 | データ[8] = 0xCAFE0006 | IB の中の MEM_WRITE が動いた |
| 2 | データ[9] = 0xCAFE0007 | IB から ring に戻り、続きを処理した |
| 3 | データ[10]、[11] = 0xFFFFFFFF | 余計な書き込みがない |
| 4 | データ[0..7] と `CP_SCRATCH[2]`（0xCAFE0001）が変わらない | 前の結果を壊していない |

- 全部そろえば 0x1F。

**記録するもの**
- G-3b と同じ項目。
- 新しく `CP_IB1_BASE`（0x928/0x929）と `CP_IB1_REM_SIZE`（0x92A）。止まったときに、IB のどこで止まったかがわかる [L]。
  - 0x928〜0x92A は CP_PROTECT[9]（0x8DE から 0xAE 個）の範囲に入る。ただしこれは書き込みの禁止（bit31 が 0）で、CPU からの読み出しは関係しない [P]。

**結果の読み方**
- 0x1F：Linux と同じ「IB で呼ぶ」形が動いた。次は描画の準備か、割り込みの準備に進める。
- ビット 2 だけ落ちた場合：IB から戻れていない。`CP_IB1_REM_SIZE` で確かめる。
- ビット 0 と 1 が落ちた場合：IB を読めていない。`CP_IB1_BASE`、FSR、FAR で確かめる。

#### 9.21.14 G-4 の実装（実機未実行）

- bit26（`EPI_GMU_PROBE_G4=0x4000000`、合計 `0x7FFFE80`）を追加した。G-3c と全前提を要求し、ワンショット解除にも含める。G-3c が成功した直後、同じ OOB の中で実行する。
- 前提確認では WPTR / shadow=30、ring[0..29]、データ[0..7]、scratch[2]=`0xCAFE0001`、MASK=0 を確認する。MASK は投入直前と fence の再送直前にも読む。MASK への書き込み、ページテーブルの切り替え、統計、CCU invalidate は追加しない。
- IB は既存 ring+0x6000 に仕様どおり6 dwordを配置する。ring[30..38] は IB 呼び出しと IRQ なしの CACHE_FLUSH_TS。データ[8..11] を `0xFFFFFFFF` で準備し、メモリバリアのあと WPTR=39 を書く。追加の確保や SMMU の変更はない。
- 待ちは既存の fenced write（10 µs × 200、同じ WPTR の再送）と idle 待ち（100 µs × 10000）を使う。エラー割り込みと hang は停止する。成功には §9.21.13 の Checks=`0x1F` を要求する。
- 各 GX アクセスの段階では breadcrumb を保存・flush し、OOB ACK / GDSCR / HM の前提を確認する。失敗時も安全に読める限り CP と IB の状態を記録し、最初の Reason を保持する。OOB 解除、slumber、reset と既存の後片付けへ進む。安全に片付いた CP 試験の失敗は GMU status=15、片付けの失敗は status=8 / KeepCx。KeepCx 時は IB とデータを含む既存メモリを保持する。

`GpuGmuG4` は REG_BINARY、356バイト（ULONG 89個）。既存の診断 ABI は変更しない。

```text
{ Cp (既存 GpuGmuG2 と同じ140バイト),
  ScratchBefore, ScratchAfter, Scratch2Before, Scratch2After,
  DataBefore[12], DataAfter[12], Packet[9], Ib[6],
  CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining,
  Checks, Prepared, MaskBefore, MaskAtSubmit, MaskAfter }
```

- ScratchBefore / After は scratch[3]、Scratch2Before / After は scratch[2]。IbBaseLow / High は CP_IB1_BASE（0x928 / 0x929）、IbRemaining は CP_IB1_REM_SIZE（0x92A）。Packet は ring[30..38]、Ib は ring+0x6000 の6 dword。
- DataBefore[0..7] は G-3c の出力、[8..11] は CPU が準備した目印。Checks は §9.21.13 の5ビット。未記録は `0xFFFFFFFF`、Prepared / Checks の初期値は0。Cp.SqeWritten=0 で SQE は再起動しない（Cp の SQE 前後と Packet[9] は未使用）。
- Reason / NtStatus は G-3c と同じ。Reason=8 は前段失敗で未実行、12 は旧状態／メモリの不整合、13 は結果不一致、15 は MASK 非0。MaskAtSubmit は最後の投入／再送前の読み取り値。

| breadcrumb | 内容 |
|---|---|
| 0x1100 | 前提確認、既存の2ページを map |
| 0x1101 | MASK、旧コマンド・データ、scratch[2..3]、WPTR / shadow |
| 0x1102 | 目印、IB、追加 ring パケットの準備 |
| 0x1103 | MASK 再確認、WPTR=39 |
| 0x1104 / 0x1105 | fence 待ち / idle 待ち |
| 0x1110〜0x1119 | scratch[3]、scratch[2]、RPTR、WPTR、HW_FAULT、CP_INT、PROTECT、STATUS_1、RBBM、INT0 |
| 0x111A〜0x111D | IB1_BASE 下位、上位、IB1_REM_SIZE、MASK |

shim とホスト試験ケースを追加した。IB の内容と ring の呼び出しを検査し、scratch / メモリ / 復帰後のイベント、両方の目印、既存データ8個と scratch[2] の破壊を個別に模擬する。fence 再送と時間切れ、idle の時間切れ、エラー割り込み、breadcrumb / map / GX の失敗、MASK の変化、前段失敗、最初の Reason と KeepCx 時のメモリ保持も対象にした。テスト、ビルド、配置、実機実行はまだ行っていない。

#### 9.21.15 v65 実機結果（2026-11-13、0x7FFFE80、G-4）

- 実行条件：版 20.0.2.65（oem123）。端末を 13:07 に再起動してから実行した。
- **結果：IB 1 段が動いた。Checks は 0x1F。**
  - EpiGpuProbeStep は 0xFFFF。
  - GpuGmuStatus、NtStatus、KeepCx、DisableStatus、CxStatus、FaultStatus はすべて 0。デバイスは Started。
- `GpuGmuG4`（356 B）：
  | 項目 | 値 |
  |---|---|
  | Cp：Attempted／Reason／Status | 1／0／0 |
  | shadow／WPTR／RPTR | 30 → **39**／39／39 |
  | Polls | 0 |
  | RBBM_STATUS／INT0／CP_HW_FAULT／CP_INT／PROTECT／STATUS_1 | 0x1／0／0／0／0／0 |
  | CP_SCRATCH[3]：前 → 後 | 0 → **0xCAFE0005** |
  | CP_SCRATCH[2]：前 → 後 | 0xCAFE0001 → 0xCAFE0001 |
  | データ[8]／[9]／[10]／[11] | **0xCAFE0006**／**0xCAFE0007**／FFFFFFFF／FFFFFFFF |
  | データ[0..7] | G-3c の後と同じ |
  | `CP_IB1_BASE`／`CP_IB1_REM_SIZE` | **0x70016000**／0（IB を最後まで処理した） |
  | MASK：前／投入時／後 | 0／0／0 |
  | Packet と IB | 仕様と一致 |
  - FSR は 0x400 で、フォルトはない。
  - G-4 が始まる前の確認には、データ[6] = 0xCAFE0004 が含まれている。この確認を通ったので、G-3c も成功していたとわかる。
- わかったこと：
  - Linux の `a6xx_submit` と同じ「ring から IB を呼ぶ」形が、zap なしの secure mode で動いた。
  - CP は IB を IOVA 0x70016000 から SMMU 経由で読んだ。
  - IB の中の PKT4 と MEM_WRITE を処理し、ring に戻って fence のイベントまで進んだ。
- ここまでの CP の段階（G-1〜G-4）で、コマンドの投入、メモリへの書き込み、fence の仕組みが一通りそろった。
- 次の候補 [I]：
  1. 割り込みを使えるようにする準備（GPU の vector を確かめる、ISR の設計）。
  2. 描画やコンピュートの準備。必要なものが多いので、Linux の調査から始める。
     - 例：シェーダの投入、`CP_SET_MARKER`、CCU の invalidate、ビンの設定。

#### 9.21.16 割り込みの準備：GPU の vector と ISR の設計（文章仕様、未実装）

**GPU の割り込み線**
- v32 系 DSDT の GPU0 `_CRS` には割り込みが 3 本あり、すべて Level／ActiveHigh／Exclusive。
- RESI の名前の並びから、Resources の順番との対応は次のとおり。

  | 順番 | GSIV | 名前 | 出どころ |
  |---|---|---|---|
  | 1 本目 | 0x73（SPI 83） | VSYNC_INTERRUPT | MDSS。今の HW VSync（EpiHwVsync=1）が使っている |
  | 2 本目 | **0x14C（SPI 300）** | **GFX_INTERRUPT** | **Adreno（RBBM）** |
  | 3 本目 | 0xCE | VIDC_INTERRUPT | ビデオ。使わない |

- SPI 300 は Linux の `kodiak.dtsi` にある gpu ノードの `interrupts = <GIC_SPI 300 IRQ_TYPE_LEVEL_HIGH>` と一致する。
- 今の `InterruptRoutine`（bdd.cxx:891）は、MessageNumber を見ずに `EpiVsyncIsr` の結果だけを返す。
- 今は RBBM_INT_0_MASK が 0 のままなので、SPI 300 がアサートされることはない。G-3c／G-4 で IRQ 付きのイベントを出したときも、立ったのは raw status（`GMU_RBBM_INT_UNMASKED_STATUS` 0x23B15）だけだった。

**わかっていないこと**
- [U] dxgkrnl が DOD の 2 本目以降の line 割り込みにも ISR をつなぐかどうか。
- [U] line 割り込みのとき MessageNumber が何になるか（0 になると思われる）。
- このため ISR は、MessageNumber で区別せずに、VSync と GPU の両方を毎回調べる作りにする。
- [U] `DxgkCbSynchronizeExecution` が 2 本目の割り込みとも同期をとるかどうか。とらない場合は、arm／disarm を GPU レジスタの操作の順番で安全にする必要がある（下の「disarm」を参照）。I-1 の試験でこれも確かめる。

**危険**
- line は level 割り込みである。ソースを unmask したのに誰も CLEAR しないと、割り込みが鳴りっぱなしになり、端末が固まる。
- GX が切れている状態で GX のレジスタ（0x201 など）を読むと、バスが止まる恐れがある。

**ISR の設計（文章仕様。実装はユーザー）**
- 状態（nonpaged、デバイス拡張に置く）：
  - `Armed`（BOOLEAN）：GX が入っていて、GPU の MMIO がマップ済みで、MASK を書いた後だけ TRUE。
  - `Mask`：今 unmask しているビット。
  - `Count`：claim した回数。
  - `Pending`：まだ DPC が処理していない status の OR。
  - `LastStatus`。
  - `StormTrip`：鳴りっぱなし対策が働いたかどうか。
- ISR の流れ：
  1. まず VSync 側を調べる（今の `EpiVsyncIsr`）。結果は覚えておくが、ここで return はしない。
  2. `Armed` が FALSE なら GPU のレジスタには触らず、VSync の結果を返す。
  3. `Armed` が TRUE なら RBBM_INT_0_STATUS（0x201）を読む。0x201 は masked status なので、unmask したビットしか出てこない。
  4. 値が 0 なら GPU の割り込みではない。VSync の結果を返す。
  5. 0 でなければ RBBM_INT_CLEAR_CMD（0x37）に同じ値を書く。そのあと `Pending |= status`、`LastStatus = status`、`Count++` として、DPC をキューする。DPC は VSync と共通の `DxgkCbQueueDpc` を使い、DPC の中で両方を処理する。
  6. 鳴りっぱなし対策：`Count` が上限（試験では 64）を超えたら、ISR の中で MASK（0x38）に 0 を書く。そして `Armed` を FALSE、`StormTrip` を TRUE にする。
  7. TRUE を返す。
  - Linux の `a6xx_irq` も同じ順番で、status を読んで CLEAR_CMD に同じ値を書き、そのあとビットごとに処理する。
  - Linux は status を読む前に GMU の keepalive に投票している。これは IFPC で GX が勝手に落ちる場合のためのものである。今の Epinephrine は試験の間ずっと GX を入れたままで、IFPC もないので、keepalive は要らない [I]。IFPC を入れるときに追加する。
- arm の手順（PASSIVE で、GX が入っている間）：
  1. CLEAR_CMD に、unmask する予定のビットを書く。これで、前の段階で残った raw status（G-3c／G-4 の bit20）を消す。
  2. `GMU_RBBM_INT_UNMASKED_STATUS` を読み、そのビットが 0 になったことを確かめる。0 にならなければ arm しない。
  3. SynchronizeExecution の中で `Armed=TRUE`、`Mask=…` とし、MASK（0x38）に書く。
- disarm の手順（GX を切る前、CP を止める前、MMIO のマップを外す前に必ず行う。失敗の経路でも行う）：
  1. MASK（0x38）に 0 を書く。これで新しいアサートが起きなくなる。
  2. CLEAR_CMD に 0xFFFFFFFF を書く。
  3. SynchronizeExecution の中で `Armed=FALSE` とする。ここを抜けた後は、ISR が GPU のレジスタを読むことはない。
  4. 2 本目の割り込みとは同期がとれない場合に備えて、最初に MASK を 0 にしておく。そうすれば、ISR が走っていても 0x201 が 0 を読むだけになる。マップを外すのは、さらに `KeFlushQueuedDpcs` を呼んだ後にする。
- 対象ビット：最初は bit20（CP_CACHE_FLUSH_TS）だけにする。
  - Linux は 1, 6, 9, 13, 14, 15, 20, 22, 23, 24, 25 を unmask している。
  - エラーのビット（CP_HW_ERROR、CP_AHB_ERROR、UCHE_OOB など）は、DPC がそれを処理できるようになってから足す。

**I-1 の試験の提案（bit28、0x1FFFFE80。G-5 の後に置く。G-5 より先にする場合は bit27）**
- 前提：
  - G-4 まで（G-5 を先にする場合は G-5 まで）成功していること。
  - データ[12] = 0xFFFFFFFF であること。CPU が先に書いておく。
- 手順：
  1. 上の arm の手順で、bit20（0x00100000）だけを unmask する。
  2. ring に `EVENT_WRITE`（CACHE_FLUSH_TS | IRQ）を 5 dword 置く。
     - 内容：0x70460004、0x80000004、0x70017030（データ[12]）、0、0xCAFE000A。
     - G-5 の後なら ring の dword 48..52 で、WPTR は 53 になる。
  3. WPTR を進める。
  4. `Count` が 1 以上になるまで待つ。PASSIVE で 1 ms ずつ、最大 100 ms。
  5. disarm の手順で disarm する。
- 記録する項目：
  - `Count`、`LastStatus`、`StormTrip`。
  - データ[12]。
  - 試験の前と後の 0x201 と 0x23B15。
  - RPTR／WPTR。
  - MASK の前／arm 後／disarm 後。
- 成功の条件：
  - `Count` が 1 以上 4 以下。
  - `LastStatus` に bit20 がある。
  - `StormTrip` が FALSE。
  - データ[12] が 0xCAFE000A。
  - disarm の後、0x201 が 0 で、0x23B15 の bit20 も 0。
- `Count` が 0 のままで、0x23B15 の bit20 が 1 のとき：dxgkrnl が 2 本目の線に ISR をつないでいない可能性がある。MASK を 0 に戻せば線は下がるので、危険はない。その場合は、次に `DXGK_INTERRUPT_TYPE` 側か、自分で `IoConnectInterruptEx` する方法を調べる [U]。

#### 9.21.17 描画・コンピュートの調査と G-5 の提案：2D の単色塗りつぶし（文章仕様、未実装）

**比べた候補**
| 候補 | 必要なもの | 判断 |
|---|---|---|
| コンピュート（`CP_EXEC_CS`） | ir3 のシェーダバイナリ、SP／HLSQ の状態、定数、UAV の設定。turnip の `tu6_init_hw` の SP／HLSQ 部分（tu_cmd_buffer.c の 716〜823 行）も要る | 大きい。後回し |
| 3D の draw | 上に加えて VS／FS、VFD、VPC、GRAS、RB の状態、ビンの設定 | もっと大きい |
| **2D ブリット（`CP_BLIT`）の単色塗りつぶし** | シェーダは要らない。RB_2D／GRAS_2D の十数個のレジスタと CCU の設定だけ | **最初の描画にちょうどよい** |

- turnip は `vkCmdClearColorImage` の一部を、この 2D エンジン（`r2d_*`）で行っている。
- 出典：Mesa の `src/freedreno/vulkan/tu_clear_blit.c`（`r2d_setup_common`、`r2d_dst_buffer`、`r2d_clear_value`、`r2d_coords`、`r2d_run`）、`tu_cmd_buffer.c`（`tu_emit_cache_flush_ccu`、`tu6_init_hw`）、`registers/adreno/a6xx.xml` と `adreno_pm4.xml`。取得元は Chromium のミラー（古い main）。

**turnip の手順（sysmem に直接描く場合）**
1. CCU を sysmem（bypass）モードにする（`tu_emit_cache_flush_ccu`）。
   - CCU の状態が変わるときは、COLOR／DEPTH を flush し（PC_CCU_FLUSH_COLOR_TS 29、PC_CCU_FLUSH_DEPTH_TS 28）、invalidate し（PC_CCU_INVALIDATE_COLOR 25、PC_CCU_INVALIDATE_DEPTH 24）、WFI してから RB_CCU_CNTL（0x8E07）を書く。
   - RB_CCU_CNTL の OFFSET はビット 23..31 で、バイト数を 12 ビット右にずらした値を入れる。GMEM（bit22）は 0 にする。
2. `r2d_setup_common`：RB_2D_UNKNOWN_8C01（0x8C01）＝0。RB_2D_BLIT_CNTL（0x8C00）と GRAS_2D_BLIT_CNTL（0x8400）に同じ値。SP_2D_DST_FORMAT（0xACC0）。
3. `r2d_dst_buffer`：RB_2D_DST_INFO（0x8C17）、RB_2D_DST（0x8C18／0x8C19、64 ビット）、RB_2D_DST_PITCH（0x8C1A）を 4 dword の PKT4 でまとめて書く。
4. `r2d_clear_value`：RB_2D_SRC_SOLID_C0..C3（0x8C2C..0x8C2F）。UNORM8 のときは、各チャンネルを 0〜255 のバイト値で入れる。
5. `r2d_coords`：GRAS_2D_DST_TL（0x8405）と GRAS_2D_DST_BR（0x8406）。X はビット 0..13、Y はビット 16..29。BR は端を含む。
6. `r2d_run`：`CP_BLIT`（opcode 0x2C）、1 dword ＝ BLIT_OP_SCALE（3）。
7. 後始末：CP_BLIT は CCU に書くので、CPU が読む前に PC_CCU_FLUSH_COLOR_TS が必要。

**CCU の bypass オフセット（a635）**
- Mesa の古い表の値：a618 は 0x10000、a630／a640 は 0x20000、a650 は 0x30000。これは「CCU の数 × 64 KB」になっている。
- この古いミラーには a635／a660 の項目がない（`freedreno_devices.py` は見つからなかった）。
- [U] a635（7c+ Gen 3 と同じ系統）は CCU が 2 つだと記憶している。そうなら 0x20000 で、RB_CCU_CNTL ＝ 0x20 << 23 ＝ **0x10000000** になる。
- 新しい Mesa の gen4（a660 系）では、RB_CCU_CNTL にほかのビットもある [U]。まず書く前の値を CPU から読んで記録し（0x8E07 は CP_PROTECT の対象外）、その値と比べる。

**レジスタの保護**
- G-1 の CP_PROTECT 表を見ると、0x8C00..0x8C2F、0x8400..0x8406、0xACC0、0x8E07 はどれも対象外。ring や IB の PKT4 から書いてよい。
- 保護されているのは 0x8E00、0x8E08、0x8E50..、0xA630..0xA7FF など。

**G-5 の提案（bit27、0xFFFFE80）**
- 描く先：16×16 画素の RGBA8（FMT6_8_8_8_8_UNORM ＝ 0x30）、リニア、pitch 64 バイト、合計 1 KB。
  - 置き場所は IOVA 0x70017400..0x700177FF（ring の RW 領域の中、64 バイト境界）。
  - その後ろの 0x70017800..0x7001783F（16 dword）を番兵にする。
  - CPU が先に、画素と番兵の 272 dword すべてに 0xFFFFFFFF を書いておく。
- 色：R=0x12、G=0x34、B=0x56、A=0x78。メモリ上の 1 画素は 0x78563412 になるはず [I]。
- IB2：IOVA 0x70016100（G-4 の IB の後ろ）、36 dword。

  | # | 中身 | dword |
  |---|---|---|
  | 1 | `EVENT_WRITE` PC_CCU_INVALIDATE_COLOR：0x70460001、25 | 2 |
  | 2 | `EVENT_WRITE` PC_CCU_INVALIDATE_DEPTH：0x70460001、24 | 2 |
  | 3 | `WAIT_FOR_IDLE`：0x70268000 | 1 |
  | 4 | RB_CCU_CNTL：0x408E0701、0x10000000 [U] | 2 |
  | 5 | RB_2D_UNKNOWN_8C01：0x488C0101、0 | 2 |
  | 6 | RB_2D_BLIT_CNTL：0x408C0001、**0x10F03080** | 2 |
  | 7 | GRAS_2D_BLIT_CNTL：0x48840001、0x10F03080 | 2 |
  | 8 | SP_2D_DST_FORMAT：0x48ACC001、**0x0000F180** | 2 |
  | 9 | RB_2D_DST_INFO..PITCH：0x408C1704、0x30、0x70017400、0、1 | 5 |
  | 10 | RB_2D_SRC_SOLID_C0..C3：0x488C2C04、0x12、0x34、0x56、0x78 | 5 |
  | 11 | GRAS_2D_DST_TL／BR：0x48840502、0、0x000F000F | 3 |
  | 12 | `CP_BLIT`：0x702C0001、3 | 2 |
  | 13 | `EVENT_WRITE` PC_CCU_FLUSH_COLOR_TS：0x70460004、29、0x70017028（データ[10]）、0、0xCAFE0008 | 5 |
  | 14 | `WAIT_FOR_IDLE`：0x70268000 | 1 |

  - 値の中身：
    - BLIT_CNTL ＝ SOLID_COLOR（bit7）｜COLOR_FORMAT 0x30（<<8）｜MASK 0xF（<<20）｜IFMT R2D_UNORM8 0x10（<<24）。SCISSOR と ROTATE は 0。
    - SP_2D_DST_FORMAT ＝ COLOR_FORMAT 0x30（<<3）｜MASK 0xF（<<12）。turnip は UNORM のとき NORM ビットを立てていない。
    - DST_INFO ＝ COLOR_FORMAT 0x30。TILE_MODE は 0（リニア）、COLOR_SWAP は 0（WZYX）、FLAGS は 0。
    - PITCH ＝ 64 >> 6 ＝ 1。
  - ヘッダは、ME_INIT（0x70C80008）、IB（0x70BF8003）、PKT4 0x885（0x48088501）と同じ計算で出した。既知の 3 つとも一致した。
- ring（G-4 の後、dword 39..47、9 dword）：
  - `INDIRECT_BUFFER`：0x70BF8003、0x70016100、0、36。
  - `EVENT_WRITE` CACHE_FLUSH_TS：0x70460004、4、0x7001702C（データ[11]）、0、0xCAFE0009。UCHE も flush する。
  - WPTR は 48 になる。
- 待ち方：G-4 と同じく `GmuCpIdleWait` を使う。
- 記録する項目：
  - RB_CCU_CNTL の前と後（CPU から読む）。
  - shadow／WPTR／RPTR、Polls。
  - RBBM_STATUS、INT0、CP_HW_FAULT、CP_INTERRUPT_STATUS、CP_PROTECT_STATUS、CP_STATUS_1。
  - CP_IB1_BASE、CP_IB1_REM_SIZE。
  - データ[10]／[11]。
  - 画素の一致数（0..256）、最初に一致しなかった番号と値、画素[0]・[15]・[16]・[255] の値。
  - 番兵が全部 0xFFFFFFFF のままか。
  - FSR。
- 成功の条件（Checks のビット）：
  - bit0：RPTR＝WPTR＝48 で、エラーのビットがない。
  - bit1：データ[10] ＝ 0xCAFE0008。
  - bit2：データ[11] ＝ 0xCAFE0009。
  - bit3：256 画素すべてが 0x78563412。
  - bit4：番兵が変わっていない。
- 失敗したときの読み方 [I]：
  - 画素がすべて 0x12345678 になったとき：チャンネルの並びが逆なだけである。描画そのものは成功している。
  - 画素が 0xFFFFFFFF のままで、データ[10] だけが書かれたとき：CCU の flush が sysmem まで届いていない。または RB_CCU_CNTL が違う。
  - CP が idle にならないとき（ハング）：turnip の `tu6_init_hw` の一部を、ring の G-5 の前に足して試す。足すのは CACHE_INVALIDATE（49）、RB_UNKNOWN_8E04 ＝ 0x00100000、RB_UNKNOWN_8E01 ＝ 0、UCHE_UNKNOWN_0E12 ＝ 0x3200000、UCHE_CLIENT_PF ＝ 4。その前に、0x8E01／0x8E04 が CP_PROTECT に入っていないかを確かめる。
  - 番兵が変わったとき：BR が端を含むことの扱いか、pitch の解釈が違う。
- G-5 の後の候補 [I]：
  1. 描く先を scanout のフレームバッファ（MDSS が今読んでいるもの）の一部にする。色の付いた矩形が画面に出れば、目で確かめられる。SMMU に、そのフレームバッファの物理アドレスをマップする必要がある。
  2. `BLIT_OP_COPY`（SP_PS_2D_SRC_* を使うコピー）。
  3. その後でコンピュート（ir3 のシェーダを手で組む）に進む。

#### 9.21.18 G-5 の実装（実機未実行）

- bit27（`EPI_GMU_PROBE_G5=0x8000000`、合計 `0xFFFFE80`）を追加した。G-4 と全前提を要求し、ワンショット解除にも含める。G-4 成功後、同じ OOB の中で実行する。以前のモードと診断 ABI は変更しない。
- 前提として WPTR / shadow=39、ring[0..38]、G-4 の IB、データ[0..11] が前段の結果と一致することを確認する。MASK=0 を求め、投入直前と fence 再送前にも再確認する。MASK には書かない。
- RB_CCU_CNTL（GPU dword 0x8E07、物理 0x03D2381C）を **CPU から先に読む**。既存のレジスタページ 0x03D23000 を一時的に map し、元の値を CcuBefore に記録する。推測値 `0x10000000` は仕様の IB にだけ含め、CPU から直接は書かない。終了時に CcuAfter も読む。両者の一致は成功条件にしない。
- IB は ring+0x6100 に36 dword、ring[39..47] は IB の呼び出しと IRQ なしの CACHE_FLUSH_TS。内容は §9.21.17 の表どおり。CPU は画素256個（ring+0x7400）と番兵16個（ring+0x7800）をすべて `0xFFFFFFFF` にする。準備後にメモリバリアを入れ、WPTR=48 を書く。追加の GPU メモリ確保や SMMU の変更はない。
- 待ちは既存の fence 待ち（最大2 ms、同じ WPTR を再送）と idle 待ち（最大1秒）を使う。エラー割り込みと hang は停止する。各段階で breadcrumb を保存・flush し、OOB ACK / GX GDSCR / HM を確認する。最初の Reason を保持し、OOB 解除、slumber、reset と既存の後片付けへ進む。安全に片付いた CP 試験の失敗は GMU status=15、片付け失敗は status=8 / KeepCx。KeepCx 時は画素・番兵・IB を含む既存メモリを保持する。

`GpuGmuG5` は REG_BINARY、564バイト（ULONG 141個）。

```text
{ Cp (既存 GpuGmuG2 と同じ140バイト), CcuBefore, CcuAfter,
  DataBefore[12], DataAfter[12], Packet[9], Ib[36],
  CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining,
  Checks, Prepared, MaskBefore, MaskAtSubmit, MaskAfter,
  PixelMatches, PixelFirstBad, PixelBadValue, Pixels[4], Sentinel[16], SentinelMatches }
```

- PixelMatches は0..256、PixelFirstBad / PixelBadValue は最初の不一致の番号／値。Pixels は画素[0]、[15]、[16]、[255]。Sentinel は番兵16個の実測値、SentinelMatches は `0xFFFFFFFF` の個数（0..16）。未記録、および不一致がなかった番号／値は `0xFFFFFFFF`。Prepared / Checks の初期値は0、一致数は準備済みのメモリを記録した時点で数える。
- Checks は §9.21.17 の5ビット（全成功=`0x1F`）。bit0 は hardware RPTR / WPTR / shadow がすべて48、INT0 の bit1 / 9 / 23 / 24 が0、RBBM / CX が idle。bit1 / 2 はデータ[10] / [11]、bit3 は全画素一致、bit4 は全番兵不変。画素の並びが予想と違う場合も、値を変換せず記録する。
- Reason / NtStatus は G-4 と同じ。前段失敗で未実行は Reason=8、旧状態／メモリの不整合は12、結果不一致は13、MASK 非0は15。Cp.SqeWritten=0、SQE は再起動しない。Cp の SQE 前後と Packet[9] は未使用。追加の Packet[9] / Ib[36] が今回のコマンド。DataBefore は前段の結果を保存する。

| breadcrumb | 内容 |
|---|---|
| 0x1200 | 前提確認、レジスタの3ページを map |
| 0x1201 | MASK、旧コマンド・IB・データ、WPTR / shadow |
| 0x1202 | 元の RB_CCU_CNTL を CPU から読む |
| 0x1203 | 画素、番兵、IB、追加 ring パケットの準備 |
| 0x1204 | MASK 再確認、WPTR=48 |
| 0x1205 / 0x1206 | fence 待ち / idle 待ち |
| 0x1210〜0x1218 | CCU、RPTR、WPTR、HW_FAULT、CP_INT、PROTECT、STATUS_1、RBBM、INT0 |
| 0x1219〜0x121C | IB1_BASE 下位、上位、IB1_REM_SIZE、MASK |

shim とホスト試験ケースを追加した。仕様の IB / ring パケット、正常な塗りつぶし、5つの Checks の個別不成立、チャンネル順の違い、最初の不一致と指定画素、16個すべての番兵、fence 再送と時間切れ、idle の時間切れ、エラー割り込み、breadcrumb / map / GX の失敗、MASK の変化、前段失敗、最初の Reason と KeepCx 時のメモリ保持を対象とする。shim は CPU による RB_CCU_CNTL への書き込みを禁止する。テスト、ビルド、配置、実機実行はまだ行っていない。

#### 9.21.19 v66 実機結果（2026-11-13、0xFFFFE80、G-5）

- 実行条件：版 20.0.2.66（oem124）。端末を 13:33 に再起動してから実行した。
- **結果：CP はすべてのパケットを処理したが、画素は 1 つも書かれなかった。Checks は 0x17（bit3 だけが不成立）。**
  - EpiGpuProbeStep は 0xFFFF。
  - GpuGmuStatus は 15（EPI_GMU_E_CP）、NtStatus は 0xC0000185（Reason 13＝結果の不一致）。
  - KeepCx、DisableStatus、FaultStatus は 0。後片付けは正常に終わり、デバイスは Started のまま。
- `GpuGmuG5`（564 B）：
  | 項目 | 値 |
  |---|---|
  | shadow／WPTR／RPTR | 39 → **48**／48／48 |
  | Polls | 0 |
  | RBBM_STATUS／INT0／CP_HW_FAULT／CP_INT／PROTECT／STATUS_1 | 0x1／0／0／0／0／0 |
  | CX_BUSY | 0x71000000（bit23 は 0） |
  | RB_CCU_CNTL：前 → 後 | **0 → 0x10000000**（IB の PKT4 は届いた） |
  | データ[10]／[11] | **0xCAFE0008**／**0xCAFE0009** |
  | `CP_IB1_BASE`／`CP_IB1_REM_SIZE` | 0x70016100／0（IB を最後まで処理した） |
  | MASK：前／投入時／後 | 0／0／0 |
  | 画素の一致数 | **0**（最初の不一致は画素[0]、値は 0xFFFFFFFF） |
  | 画素[0]／[15]／[16]／[255] | すべて 0xFFFFFFFF（CPU が書いた値のまま） |
  | 番兵 | 16 個とも 0xFFFFFFFF（変化なし） |
  | Packet と IB | 仕様と一致 |
  - FSR は 0x400 で、私たちの context bank にフォルトはない。
- わかったこと：
  - CP 自身の書き込み（PKT4 による RB_CCU_CNTL、CCU_FLUSH_COLOR_TS と CACHE_FLUSH_TS のタイムスタンプ）はすべて届いた。
  - `CP_BLIT` も CP の処理としては終わり、GPU は idle になった。ハングもエラー割り込みもない。
  - しかし 2D エンジン（RB）の書き込みは、見ている 1 KB にも番兵にも現れなかった。
  - RB_CCU_CNTL の値は、新しい Mesa（AOSP のミラー、§9.21.20）で確かめた値と一致した。CCU のオフセットは原因ではない。

#### 9.21.20 画素が書かれない原因の候補と G-5b の提案（文章仕様、未実装）

**新しい Mesa で確かめたこと**（AOSP `platform/external/mesa3d` main：`freedreno_devices.py`、`tu_device.cc`、`tu_cmd_buffer.cc`、`tu_clear_blit.cc`、`a6xx.xml`）
- a635（chip_id 0x06030500、「Adreno 7c+ Gen 3」系）は `[a6xx_base, a6xx_gen4]`、`num_ccu = 2`。
- `ccu_offset_bypass` ＝ depth の CCU キャッシュ（2 × 64 KB）の後ろ ＝ **0x20000**。`has_gmem_fast_clear` は真、`concurrent_resolve` は偽。したがって RB_CCU_CNTL ＝ **0x10000000** で正しい（§9.21.17 の [U] は解消）。
- a635 の magic_regs：
  | レジスタ | 値 |
  |---|---|
  | RB_DBG_ECO_CNTL（0x8E04） | 0x04100000（blit 用も同じ値） |
  | RB_UNKNOWN_8E01 | 0 |
  | UCHE_UNKNOWN_0E12 | **0x00000001** |
  | UCHE_CLIENT_PF（0xE19） | 0x00000084（今の G-1 表では 0x81） |
  | PC_MODE_CNTL | 0x1F |
  | PC_POWER_CNTL | 1 |
  | SP_CHICKEN_BITS | 0x00001400 |
  | SP_DBG_ECO_CNTL | 0x00000006 |
  | TPL1_DBG_ECO_CNTL | 0x05008000 |
  | VPC_DBG_ECO_CNTL | 0x02000000 |
  | GRAS_DBG_ECO_CNTL、HLSQ_DBG_ECO_CNTL | 0 |
- turnip はコマンドバッファの始めに必ず `tu6_init_static_regs` でこれらを書く。`vkCmdClearColorImage` の r2d は、その状態を前提にしている。
- 新しい `r2d_run` は、`RB_DBG_ECO_CNTL_blit` が通常の値と違う GPU でだけ、CP_BLIT の前後で RB_DBG_ECO_CNTL を書き換える。a635 は同じ値なので、追加の手順はない。
- `r2d_setup_common` の中身は、古い版と同じだった（A7XX 用の TPL1_2D_SRC_CNTL を除く）。

**候補**
1. **secure mode** [I]。いちばん疑わしい。
   - CP はリセット直後の secure mode のままである。zap も `CP_SET_SECURE_MODE 0` も送っていない（0xF400 にも触れていない）。
   - Adreno の content protection では、secure mode の間、描画系（RB／CCU など）のメモリアクセスは secure の印を付けて出ると考えられる [I]。その場合、書き込みは TZ が持つ secure の context bank に行くか、捨てられる。私たちの CB（FSR 0x400）にフォルトが出ないこととも合う。
   - これまでの G-3〜G-4 で動いたのは、すべて CP 自身のアクセスだった。これとも矛盾しない。
2. **初期化の不足** [I]：上の magic_regs、とくに RB_DBG_ECO_CNTL と UCHE_UNKNOWN_0E12。
3. **別の場所に書いた**：番兵が変わっていないので、近くではない。可能性は低いが、念のため広く調べる。

**G-5b の提案（bit28、0x1FFFFE80）**
- 目的：候補 2 と 3 を一度に確かめる。どちらでもなければ、候補 1（secure mode）が残る。
- 前提：G-5 まで（データ[10]／[11] と、G-5 の ring と IB を含む）。G-5 の Checks は 0x17 でもよい。画素がまだ全部 0xFFFFFFFF であることを確かめてから進む。
- CPU が先に読んで記録する（読むだけ）：
  - 0x8E04、0x8E01、0xE12、0xE19。
  - SMMU の GR0 の sGFSR（0x48）、sGFSYNR0（0x50）、sGFSYNR1（0x54）、sGFSYNR2（0x58）。上の候補 1 で secure 以外の未知の SID が出ていれば、ここに出る可能性がある。書き込みはしない。
- IB3：IOVA 0x70016200、14 dword。
  | # | 中身 | dword |
  |---|---|---|
  | 1 | `EVENT_WRITE` CACHE_INVALIDATE：0x70460001、49 | 2 |
  | 2 | `WAIT_FOR_IDLE`：0x70268000 | 1 |
  | 3 | RB_DBG_ECO_CNTL：0x408E0401、0x04100000 | 2 |
  | 4 | RB_UNKNOWN_8E01：0x408E0101、0 | 2 |
  | 5 | UCHE_UNKNOWN_0E12：0x400E1201、0x00000001 | 2 |
  | 6 | `WAIT_FOR_IDLE`：0x70268000 | 1 |
  | 7 | `INDIRECT_BUFFER`（G-5 の IB2 をもう一度呼ぶ）：0x70BF8003、0x70016100、0、36 | 4 |
  - IB の中から IB を呼ぶ（IB2 になる）のを避けたい場合は、#7 を ring に置いてもよい。下の ring の案はそうしている。その場合、IB3 は #1〜#6 の 10 dword になる。
  - 0x8E04、0x8E01 は CP_PROTECT の対象外（0x861 は 0x8E00 だけ）。0xE12 も対象外（0x85D は 0xE03..0xE0F）。
- ring（dword 48..）：
  - `INDIRECT_BUFFER`：0x70BF8003、0x70016200、0、10（IB3 の #1〜#6）。
  - `INDIRECT_BUFFER`：0x70BF8003、0x70016100、0、36（G-5 の IB2 そのまま）。
  - `EVENT_WRITE` CACHE_FLUSH_TS：0x70460004、4、0x70017030（データ[12]）、0、0xCAFE000A。
  - 合計 13 dword で、WPTR は 61。データ[10] は IB2 の CCU flush でもう一度 0xCAFE0008 になる（変化しない）。
- 終わった後に記録する：
  - G-5 と同じ項目（画素、番兵、データ[10..12]、レジスタ）。
  - 0x8E04、0x8E01、0xE12 の後の値（届いたかどうか）。
  - SMMU の sGFSR／sGFSYNR0..2 の後の値。
  - **広い走査**：ring の領域 32 KB のうち、ring の dword 0..60、IB（0x6000..0x623F）、データ（0x7000..0x703F）、画素と番兵（0x7400..0x783F）を除いた範囲で、0x78563412、0x12345678、0x00000012 のどれかに一致する dword の数と、最初の位置。
- 成功の条件（Checks）：bit0＝RPTR／WPTR／shadow 61 でエラーなし、bit1＝データ[12] ＝ 0xCAFE000A、bit2＝画素 256 個がすべて 0x78563412、bit3＝番兵が不変。0x1F ではなく 0xF が全成功。
- 読み方 [I]：
  - 画素が書かれた：候補 2（初期化の不足）だった。どのレジスタが効いたかは、後で 1 つずつ外して調べる。
  - 広い走査で見つかった：候補 3。アドレスや pitch の解釈を直す。
  - どちらもない：候補 1（secure mode）がいちばん有力になる。そこから先は zap shader の読み込み（SCM／PAS 経由）が必要になる。これは qcscm などの扱いを含む大きな判断なので、ユーザーと相談して決める。

#### 9.21.21 G-5b の実装（実機未実行）

- bit28（`EPI_GMU_PROBE_G5B=0x10000000`、合計 `0x1FFFFE80`）を追加した。G-5 と全前提を要求し、ワンショット解除にも含める。G-5 の Checks=`0x17` / Reason=13 / `STATUS_IO_DEVICE_ERROR` は続行可能とするが、時間切れ、アクセス・breadcrumb・map の失敗、エラー割り込みは許容しない。
- 実際の入口では WPTR / shadow=48、旧 ring と IB、データ[0..11]、全256画素と番兵16個が前段の期待値であることを再確認する。画素は全個 `0xFFFFFFFF` が必要。G-5 がすでに描画に成功した場合は、過去の画素を G-5b の結果と取り違えないよう、ここで停止する。
- 採用したのは IB を入れ子にしない案。ring[48..60] から ring+0x6200 の10 dword IB（CACHE_INVALIDATE、WFI、3レジスタ、WFI）、既存の ring+0x6100 の G-5 IB、最後の CACHE_FLUSH_TS の順に実行する。WPTR=61、データ[12] に `0xCAFE000A`。画素と番兵は入口の値を保ち、CPU から再初期化しない。追加の GPU メモリ確保や SMMU マッピング変更はない。
- MASK=0 を入口、投入・fence 再送前に確認し、MASK には書かない。magic レジスタの書き込みは CP の IB だけで行う。0xE19 は前後を読むだけ。レジスタページ 0 / 0x2000 / 0x23000 / 0x3000 を一時的に map し、OOB 解除より前に unmap する。
- `EpiSmmuQueryGlobalFault` を追加した。既存の SMMU context と CX 窓を確認し、GR0 の 0x48 / 0x50 / 0x54 / 0x58 を読むだけ。clear / acknowledge は行わない。前後の値と各呼び出しの NTSTATUS を保存する。global 診断の読み取り失敗は記録のみで、描画の成功条件には追加しない。
- 最後に既存の32 KB ring を CPU から走査する。除外はバイトの半開区間 `[0,0xF4)`、`[0x6000,0x6240)`、`[0x7000,0x7040)`、`[0x7400,0x7840)`。対象は7699 dword。`0x78563412` / `0x12345678` / `0x00000012` それぞれの一致数と最初の **ring 内バイト位置**を記録する。見つかったこと自体は描画の成功条件にしない。
- Checks は仕様の4ビットで、全成功=`0xF`。bit0 は hardware RPTR / WPTR / shadow=61、エラーなし・idle、bit1 はデータ[12]、bit2 は全画素、bit3 は全番兵。既存の `GpuGmuG5` は変更せず失敗の記録も保持する。許容した G-5 の画素不一致だけで全体を失敗にせず、G-5b の結果を使う。後片付けの失敗は引き続き status=8 / KeepCx を優先する。

`GpuGmuG5b` は REG_BINARY、764バイト（ULONG 191個）。既存 ABI は変更しない。

```text
{ Draw (既存 GpuGmuG5 と同じ564バイト), Data12Before, Data12After,
  Packet[13], Ib[10], MagicBefore[4], MagicAfter[4],
  GlobalStatus[2], GlobalBefore[4], GlobalAfter[4],
  ScanCount[3], ScanFirst[3], ScanDwords }
```

- Magic の順は 0x8E04 / 0x8E01 / 0xE12 / 0xE19。Global の順は sGFSR / sGFSYNR0 / 1 / 2。Scan の順は上記3色。未記録と最初の一致なしは `0xFFFFFFFF`、GlobalStatus の初期値は `STATUS_NOT_FOUND`。Draw.Prepared / Checks は0から始める。走査を実行した場合だけ一致数は0以上になる。
- Draw.DataBefore / After はデータ[0..11]、Data12Before / After は別に保存する。Draw.Packet[9] は未使用、今回の ring は外側の Packet[13] に保存する。Draw.Ib[36] は再利用した G-5 の IB、外側の Ib[10] が初期化 IB。Draw の画素・番兵・CCU・CP・FSR の項目は G-5 と同じ。

| breadcrumb | 内容 |
|---|---|
| 0x1300 / 0x1301 | map / 前段の状態と MASK の確認 |
| 0x1302〜0x1305 | magic レジスタ4個の元の値 |
| 0x1306 / 0x1307 | 元の CCU / global fault |
| 0x1308 / 0x1309 | IB と追加 ring の準備 / WPTR=61 |
| 0x130A / 0x130B | fence / idle 待ち |
| 0x1310〜0x131C | G-5 と同じ順の GX 診断 |
| 0x1320〜0x1323 / 0x1324 | magic レジスタ前後比較用の値 / global fault の後 |

shim と試験ケースに、G-5 の Checks=0x17 からの正常続行、4条件の個別不成立、global 診断失敗の記録、走査の境界と3種類の値、前提・breadcrumb・fence・idle・エラー割り込み、全体結果の選択、KeepCx 時の保持を追加した。SMMU の global 読み取りがレジスタを書き換えない試験も追加した。テスト、ビルド、配置、実機実行は行っていない。

#### 9.21.22 v67 実機結果（2026-11-13、0x1FFFFE80、G-5b）

- 実行条件：版 20.0.2.67（oem125）。端末を 16:56 に起動し、配置のあとに実行した（配置のときは EpiGpuProbe＝0 で、GX には触れていない）。
- **結果：magic レジスタは届いたが、画素はやはり 1 つも書かれなかった。G-5b の Checks は 0xB（bit2 だけが不成立）。広い走査にも何も出なかった。**
  - EpiGpuProbeStep は 0xFFFF。GpuGmuStatus は 15、NtStatus は 0xC0000185（Reason 13）。
  - KeepCx、DisableStatus、FaultStatus は 0。デバイスは Started。
- `GpuGmuG5`（G-5 の部分）は v66 とほぼ同じで、Checks 0x17、画素の一致は 0。
- `GpuGmuG5b`（764 B）：
  | 項目 | 値 |
  |---|---|
  | shadow／WPTR／RPTR | 48 → **61**／61／61 |
  | RBBM_STATUS／INT0／CP_HW_FAULT／CP_INT／PROTECT／STATUS_1 | 0x1／0／0／0／0／0 |
  | RB_CCU_CNTL：前 → 後 | 0x10000000 → 0x10000000 |
  | データ[12]：前 → 後 | 0 → CPU が 0xFFFFFFFF にした後 → **0xCAFE000A** |
  | 0x8E04（RB_DBG_ECO_CNTL）：前 → 後 | 0x00100000 → **0x04100000** |
  | 0x8E01：前 → 後 | 0xDEAFBEAD → 0xDEAFBEAD（CPU からは読めないレジスタ） |
  | 0xE12（UCHE_UNKNOWN_0E12）：前 → 後 | 0 → **1** |
  | 0xE19（UCHE_CLIENT_PF）：前 → 後 | 0x81 → 0x81 |
  | SMMU sGFSR／sGFSYNR0..2：前／後 | すべて 0／すべて 0 |
  | 画素の一致数／画素[0]・[15]・[16]・[255] | **0**／すべて 0xFFFFFFFF |
  | 番兵 | 16 個とも 0xFFFFFFFF |
  | 走査（7699 dword）：0x78563412／0x12345678／0x00000012 | **0／0／0** |
  | IB1_BASE／REM_SIZE | 0x70016100／0（G-5 の IB を最後まで処理した） |
  | FSR | 0x400 |
- わかったこと：
  - 候補 2（初期化の不足）：RB_DBG_ECO_CNTL と UCHE_UNKNOWN_0E12 を Mesa の値にしても変わらなかった。少なくともこの 3 つは原因ではない。
  - 候補 3（別の場所に書いた）：ring の領域 32 KB のどこにも、塗った色の値は現れなかった。私たちの CB にも、SMMU の global にもフォルトはない。
  - したがって、RB の書き込みは私たちの context bank を通っていない。**候補 1（secure mode のため、描画系の書き込みが secure の側に行くか捨てられる）が、いちばん有力になった** [I]。
  - 残る小さな候補 [I]：ほかの magic レジスタ（PC_POWER_CNTL＝1、SP_CHICKEN_BITS、PC_MODE_CNTL など）。2D エンジンは SP_2D_DST_FORMAT を使うので、SP 側の設定が要る可能性はゼロではない。
- 次に決めること（ユーザーの判断）：
  1. zap shader を読み込んで `CP_SET_SECURE_MODE 0` を送る道（§9.20.5）。TZ の PAS（SCM）を呼ぶ手段が要る。qcscm を戻すか、自前の SCM 呼び出しを作るかを決める必要がある。
  2. その前に、残りの magic レジスタを全部書く G-5c で、候補 2 を完全に消しておく道。安くて安全だが、効く見込みは低い [I]。

#### 9.21.23 zap shader の調査と Z-1 の提案（文章仕様、未実装）

ユーザーの判断で 1（zap）に進む。この節は調査と仕様だけで、コードは書いていない。

**Linux の手順**（master：`a6xx_gpu.c` の `hw_init`、`adreno_gpu.c` の `zap_shader_load_mdt`、`soc/qcom/mdt_loader.c`、`firmware/qcom/qcom_scm.c`、`qcom_scm-smc.c`、`qcom_scm.h`）
1. `a6xx_cp_init`（ME_INIT）が終わって idle になった後、GX が入ったまま `a6xx_zap_shader_init` を呼ぶ。1 回の起動で 1 回だけ（`static bool loaded`）。
2. `qcom_mdt_load`：
   1. メタデータ（ELF ヘッダ＋ハッシュのセグメント）を、物理的に連続で 4 KB 境界、キャッシュなしのバッファに置く。
   2. SCM `PAS_INIT_IMAGE(13, メタデータの物理アドレス)` を呼ぶ。
   3. 再配置できる（relocatable）イメージなら、`PAS_MEM_SETUP(13, 読み込み先, サイズ)` を呼ぶ。
   4. PT_LOAD のセグメントを、読み込み先にコピーする。
3. `qcom_pas_auth_and_reset(13)`：TZ がイメージを検証し、GPU の secure 側を設定する [I]。
4. 成功したら、ring で `CP_SET_SECURE_MODE`（0x70E60001、本体 0）を送って idle を待つ。zap がない端末だけ、代わりに 0xF400 を 0 にする（Epinephrine では禁止のまま）。

**SCM の呼び出し形式**（SMCCC、SiP、64 ビット、std call）
- x0 ＝ 0x42000000 ｜ (svc << 8) ｜ cmd、x1 ＝ arginfo、x2..x5 ＝ 引数、x6 ＝ 0、x7 ＝ 0。
- 戻り値：x0 ＝ 0 なら成功（負なら SCM のエラー）、x1..x3 ＝ 結果。PAS の呼び出しは、x0 が 0 で x1 も 0 のときだけ成功とみなす。
- arginfo ＝ 引数の数 ｜ (型 << (4 + 2×i))。型は VAL＝0、RO＝1、RW＝2。

  | 呼び出し | x0 | x1（arginfo） | 引数 |
  |---|---|---|---|
  | PAS_IS_SUPPORTED | 0x42000207 | 0x01 | 13 |
  | PAS_INIT_IMAGE | 0x42000201 | **0x82**（VAL, RW） | 13、メタデータの物理アドレス |
  | PAS_MEM_SETUP | 0x42000202 | 0x03 | 13、読み込み先の物理アドレス、サイズ |
  | PAS_AUTH_AND_RESET | 0x42000205 | 0x01 | 13 |

- やり直しの規則（`qcom_scm-smc.c`）：
  - x0 ＝ 1（INTERRUPTED）：x0 ＝ 1、x6 ＝ 返ってきた x6（セッション ID）、ほかの引数は同じで、もう一度 SMC する。
  - x0 ＝ −12（V2_EBUSY）：30 ms 待って、最初から同じ呼び出しをやり直す。最大 20 回。
  - x0 ＝ 2（WAITQ_SLEEP）：新しい TZ だけの仕組み。この端末で出たら、失敗として止める。
- Linux は呼び出しの前後に、暗号エンジンの帯域（interconnect）を投票している。Windows では、これを同じようには行えない [U]。TZ が自分で投票していれば問題ない。

**ファームウェア**（`stock-rom/vx/firmware/`。Nothing の署名なので、この端末の TZ で検証が通るはず [I]）
- `a660_zap.elf`（14264 B、SHA-256 ADB53DED…87965D6E0）を 1 つだけ使う。`.mdt`（6708 B）＝`.b00`＋`.b01`、`.b01` と `.b02` は `.elf` の 0x1000 と 0x3000 にある中身と同じことを確かめた。
- プログラムヘッダは 3 つ：
  | # | type | ファイル上の位置 | paddr | filesz／memsz | flags | 意味 |
  |---|---|---|---|---|---|---|
  | 0 | NULL | 0 | 0 | 0x94／0 | 0x07000000 | ELF ヘッダ |
  | 1 | NULL | 0x1000 | 0x6000 | 0x19A0／0x2000 | 0x02200000 | ハッシュのセグメント（flags & 0x07000000 ＝ 0x02000000） |
  | 2 | LOAD | 0x3000 | 0x5000 | 0x7B8／0x7B8 | **0x08000007** | 本体。bit27 ＝ **relocatable** |
- メタデータ ＝ `.elf` の [0, 0x94) ＋ [0x1000, 0x29A0)、合計 0x1A34（6708）B。
- relocatable なので、`MEM_SETUP` のサイズは ALIGN(0x5000＋0x7B8, 4K) − 0x5000 ＝ **0x1000**。セグメントは読み込み先の先頭（オフセット 0）に 0x7B8 B をコピーする。

**読み込み先：Linux の 0x8B71A000 は使わない**
- Linux の DT（`kodiak.dtsi`）は `gpu_zap_mem: zap@8b71a000`（0x2000）を使う。
- しかしこの端末の Windows では、PIL ドライバ（qcPILC、`ACPI\QCOM06E0`）の `SubsystemLoad\DHMS` が 0x8B200000..0x8B7FFFFF を使っている。0x8B71A000 はその中にある。書けば DHMS を壊す恐れがある。
- 代わりに、同じ設定にある **`SubsystemLoad\GFXSUC`（0x8B110000、0x5000、境界 0x1000）** を使う。これは Windows で GPU の secure microcode（zap）のために取ってある場所で、qcdx を入れていない今は使われていない [I]。イメージは relocatable なので、場所は `MEM_SETUP` で TZ に伝わる。
- [U] `PilConfig\HypProtectionEnabled` ＝ 1。この場所が HLOS（Windows）から書ける状態かどうかはわからない。書けなければ、CPU のコピーが例外になり、端末が bugcheck する恐れがある（再起動で戻る）。

**Windows の状況**
- `HypervisorPresent` は False。Windows は EL1 で動いている。
- qcPILC、qcPILFC、qcsubsys、QcTrEE に加えて、**qcscm、qcsecapp、QCRPEN も Running になっている**。メモリには「この 3 つは入れない」という 2026-11-07 の記録があるので、いつ戻ったのかをユーザーに確かめたい。
- qcscm が SCM の呼び出しを直列化しているはずなので、Epinephrine が自分で SMC すると、別の CPU からの呼び出しと重なることがある。TZ はそのとき EBUSY を返すので、上のやり直しの規則で扱う [I]。

**SMC の出し方**
- MSVC には `smc` の intrinsic がない。armasm64 の .asm に、x0..x7 を構造体から読んで `smc #0` を実行し、x0..x3 と x6 を書き戻す関数を 1 つ置く。vcxproj に MARMASM のビルド規則を足す必要がある。
- PASSIVE_LEVEL で呼ぶ。std call は時間がかかることがある（ハッシュの検証）。

**Z-1 の提案（bit29、0x3FFFFE80。G-5b の後に置く）**
- 前提：G-5b まで（G-5b の Checks ＝ 0xB と、画素が全部 0xFFFFFFFF のままであることを含む）。
- 置く場所：G-5b の後、同じ OOB の中。TZ の GPU の reset が GPU のレジスタを触るので、GX が入っている間に行う [I]。
- 手順：
  1. `C:\Epinephrine\fw\a660_zap.elf` を読む（SQE と同じ仕組み）。サイズ 14264 と、上のプログラムヘッダの値がすべて一致することを確かめる。
  2. `PAS_IS_SUPPORTED(13)`。x0 ＝ 0 かつ x1 ＝ 1 でなければ止める。
  3. メタデータ用に、連続で 4 KB 境界、キャッシュなしのバッファ（2 ページ）を取り、6708 B をコピーする。
  4. `PAS_INIT_IMAGE(13, そのバッファの物理アドレス)`。
  5. `PAS_MEM_SETUP(13, 0x8B110000, 0x1000)`。
  6. 0x8B110000 の 1 ページを、キャッシュなしでマップする。`.elf` の 0x3000 から 0x7B8 B をコピーし、残りは 0 で埋める。バリアを入れてからマップを外す。
  7. `PAS_AUTH_AND_RESET(13)`。
  8. メタデータのバッファを解放する。
  9. 2〜7 のどれかが失敗したら、`CP_SET_SECURE_MODE` は送らない。そのまま後片付けへ進む。一度でも INIT_IMAGE が成功していたら、TZ に状態が残るので、同じ起動の中で Z-1 をやり直さない。
  10. すべて成功したら、ring（dword 61..）に次を置く。
      - `CP_SET_SECURE_MODE`：0x70E60001、0。
      - `WAIT_FOR_IDLE`：0x70268000。
      - `INDIRECT_BUFFER`：0x70BF8003、0x70016100、0、36（G-5 の IB2 をもう一度）。
      - `EVENT_WRITE` CACHE_FLUSH_TS：0x70460004、4、0x70017034（データ[13]）、0、0xCAFE000B。
      - 合計 12 dword で、WPTR は 73。
  11. G-5 と同じく、fence 待ちと idle 待ちをする。
- 記録する項目：
  - SCM の呼び出しごとに、x0、x1、x2、x3、やり直しの回数（INTERRUPTED と EBUSY を別に）。
  - ファイルのサイズと、確かめたヘッダの値。メタデータの物理アドレス。
  - 0x8B110000 にコピーした後の先頭 4 dword を読み返した値。
  - G-5 と同じ項目（画素、番兵、データ[12..13]、レジスタ、FSR、global fault）。
- 成功の条件（Checks）：
  - bit0：4 つの SCM 呼び出しがすべて成功。
  - bit1：RPTR／WPTR／shadow が 73 で、エラーがない。
  - bit2：データ[13] ＝ 0xCAFE000B。
  - bit3：256 画素がすべて 0x78563412。
  - bit4：番兵が不変。
  - 全成功は 0x1F。
- 読み方 [I]：
  - bit0 だけが立たない：TZ が拒否した。どの呼び出しで、どのエラーかを見る。INIT_IMAGE で失敗なら署名かメタデータ、MEM_SETUP なら場所、AUTH なら帯域かイメージを疑う。
  - SCM が成功して、bit3 も立った：secure mode が原因だったことが確定する。
  - SCM が成功したのに、画素が出ない：secure mode 以外の原因がまだある（SP 側の magic レジスタなど）。
- 危険：
  - 0x8B110000 への書き込みが hyp に止められれば、bugcheck になる（再起動で戻る）。
  - TZ の中で何かが壊れても、再起動で元に戻ると考えられる。ただし RPMB などの secure storage には触れない呼び出しだけを使う。
  - 0xF400 は、この段階でも読み書きしない。

**Z-1 の実装の注意（補足）**

- 準備の段階：GX を入れる前に済ませる（PASSIVE）
  - ファイルを読み、上の表の値をすべて確かめ、メタデータのバッファを作るところまでを、GX を入れる前に行う。GX を入れている時間を短くし、ファイルの問題なら GX に触れる前に止めるためである。
  - どれかが違ったら、Z-1 は実行しない。Reason を記録して、G-5b までで終える。
- メモリの書き方
  - メタデータのバッファ：
    - 2 ページ（0x2000）を、物理的に連続、4 KB 境界、キャッシュなしで取る。4 GB より下にあると安全 [I]。例：`MmAllocateContiguousNodeMemory(0x2000, 0, 0xFFFFFFFF, 0, PAGE_READWRITE|PAGE_NOCACHE, MM_ANY_NODE_OK)`。
    - [0, 0x94) と [0x1000, 0x29A0) を続けて置き、残りは 0 で埋める。
  - 0x8B110000 は `PAGE_READWRITE|PAGE_WRITECOMBINE` でマップする（Linux も `MEMREMAP_WC`）。`PAGE_NOCACHE` だと Device 属性になり、そろっていないアクセスが例外になる。
  - キャッシュなしのメモリや WC のメモリには、`RtlCopyMemory`／`RtlZeroMemory` を使わない。4 バイト単位の単純なループで書く。これらの関数は、そろっていないアクセスや `DC ZVA` を使うことがあるからである。
  - 書き終えたら `KeMemoryBarrier` を入れる。0x8B110000 は、先頭の 4 dword を読み返して記録してから、マップを外す。
- SMC を出す関数（armasm64）
  - 引数と結果は、`struct EPI_SMC_REGS { ULONG64 X[8]; }` のような構造体 1 つで受け渡す。入るときに X[0..7] を x0..x7 に読み込み、`smc #0` の後で x0..x3 と x6 を書き戻す。
  - 構造体へのポインタは、callee-saved の x19 などに置く。関数の入口でスタックに退避し、出口で戻す。
  - x18 は Windows のプラットフォームレジスタ（TEB）なので、読み書きしない。SMCCC では、x18〜x30 は SMC の前後で保たれる。
  - SMC の前に `dsb sy` を入れておくと安心である。
  - vcxproj に MARMASM（armasm64）のビルド規則を足す必要がある。
- やり直しは C の側で扱う：
  | 返ってきた x0 | 意味 | 扱い |
  |---|---|---|
  | 0 | 呼び出しは成功 | x1 で PAS の結果を見る（IS_SUPPORTED は 1、ほかは 0 で成功） |
  | 1（INTERRUPTED） | TZ の中で割り込まれた | x0 ＝ 1、x6 ＝ 返ってきた x6 にして、ほかはそのままもう一度 SMC する。回数を数え、上限（例：1000 回）で失敗にする |
  | −12（0xFFFFFFFFFFFFFFF4、EBUSY） | ほかの呼び出し（qcscm など）と重なった | 30 ms 待って（PASSIVE で `KeDelayExecutionThread`）、最初からやり直す。最大 20 回 |
  | 2（WAITQ_SLEEP） | 新しい TZ だけの仕組み | 失敗として止める |
  | そのほかの負の値 | SCM のエラー | 生の値を記録して止める |
- 診断（GpuGmuZ1 として。細かい並びは実装に任せる）
  - G-5 と同じ描画の記録（画素、番兵、レジスタ、FSR、global fault）。データ[13] の前後。
  - ファイルのサイズ、ヘッダを確かめた結果（どの項目で違ったか）、メタデータの物理アドレス。
  - SCM の呼び出しごとに、x0、x1、x2、x3、INTERRUPTED の回数、EBUSY の回数、呼んだかどうか。
  - 0x8B110000 に書いた後の、先頭 4 dword の読み返し。
  - ring の 12 dword（Packet）。
- breadcrumb
  - SCM の呼び出しの直前と直後、0x8B110000 をマップする直前と書く直前に、それぞれ breadcrumb を書いて、レジストリを flush する。端末がリセットされても、どこで止まったかを読めるようにするためである。
  - 例：0x1400 前提、0x1401〜0x1408 は C-1〜C-4 の前後、0x1409 マップ、0x140A コピー、0x140B SET_SECURE_MODE の投入、0x140C／0x140D は fence／idle。
- 配置：
  - 私が `stock-rom/vx/firmware/a660_zap.elf` を、端末の `C:\Epinephrine\fw\` にコピーする。
  - SHA-256 が ADB53DED…87965D6E0 であることを確かめてから実行する。

#### 9.21.24 Z-1 の実装（実機未実行）

- bit29（`EPI_GMU_PROBE_Z1=0x20000000`、合計 `0x3FFFFE80`）を追加した。bit28 以下の前提を要求し、ワンショット解除に含める。G-5b の Checks=`0xB`、Reason=13、`STATUS_IO_DEVICE_ERROR` だけを許容して続行する。実際の入口でも WPTR / shadow=61、旧 ring / IB、データ[0..12]、全画素 `0xFFFFFFFF`、番兵を確認する。
- `epi_zap.cxx/.hxx` が ELF 検査と PAS を担当する。`epi_smc.asm` は x0..x7 をロードして `smc #0`、x0..x3 と x6 を保存する。x19 と fp/lr を保存し、WDK の unwind マクロを使う。vcxproj に ARM64 の MARMASM props / targets と入力ファイルを追加した。x64 で SMC は発行しない。
- `C:\Epinephrine\fw\a660_zap.elf` は CX 窓に入る前にファイルとして読む。14264バイト、ELF32 little-endian の ident、ヘッダ全フィールド、3個のプログラムヘッダ全フィールドを固定値で検査し、PAS の前にも再検査する。署名の検証は PAS が行う。元ファイルの SHA-256 は `adb53ded0ba4e37cd7204f2399cac80c12aa1188c5ce010929323d687965d6e0`。
- PAS の順と引数は §9.21.23 の表どおり。ISSUPPORTED は raw x0=0 / x1=1、残り3個は raw x0=0 / x1=0 を要求する。INTERRUPTED は同じ引数、x0=1、返った x6 を使って続行する。無限ループを避け、合計1024回で停止する。EBUSY は30 ms待って最初の呼び出しを最大20回再試行する。WAITQ_SLEEP は停止し、WAITQ サービスは呼ばない。
- メタデータは連続・非キャッシュの2ページ。ファイルの `[0,0x94)` と `[0x1000,0x29A0)` を連結し、残りを0にする。MEM_SETUP は `0x8B110000` / `0x1000`。対象ページには、MMIO 向けの整列した DWORD 書き込みで本体1976バイトと残りの0を置き、バリア後に先頭4 dwordを読む。Linux の `0x8B71A000` は使わない。
- **最初の対象書き込みの直前は breadcrumb `0x1403`。** `GpuGmuZ1Pas` と EpiGpuProbeStep の保存・flush、GX の前提確認がすべて成功したときだけ書く。各 SMC の直前と結果の後にも同じ保存を行う。保存・GX 確認の失敗では先へ進まない。
- 自前の呼び出しは interlocked の所有権で直列化する。さらに `EpiDiag\ZapOnce` を volatile キーとして最初の SMC より前に作る。既存なら SMC を出さず停止する。INIT 成功、または未完了の monitor session があればキーを残すため、ドライバーを再ロードしても同じブート中には再実行できない。INIT より前の通常失敗や、INIT が完了してエラーを返した経路では、自分が作ったキーを削除する。途中でクラッシュしてキーが残った場合も、再起動まで再実行しない。
- 通常の完了経路ではメタデータを解放する。WAITQ_SLEEP、INTERRUPTED 上限、未完了の session を残したままの checkpoint 失敗などでは、TZ が参照中かもしれないのでメタデータを隔離して保持する（MetadataKept=1）。PAS_SHUTDOWN は送らない。qcscm / qcsecapp / QCRPEN の設定変更や呼び出しはしない。
- 4個の PAS がすべて成功した場合だけ、CP の WPTR / shadow=61 が保たれていることを再確認し、仕様の12 dwordを ring[61..72] に置く。SET_SECURE_MODE 0、WFI、既存 G-5 IB、CACHE_FLUSH_TS の順。WPTR=73、データ[13]=`0xCAFE000B`。MASK は引き続き読むだけ、0xF400 にも触れない。
- 全成功は Checks=`0x1F`。bit0 は4個の raw SCM 結果、bit1 は RPTR / WPTR / shadow=73 と idle / エラーなし、bit2 はデータ[13]、bit3 は全画素、bit4 は全番兵。G-5 / G-5b の既存診断は保持し、許容した画素不一致だけで全体を失敗にしない。Z-1 の失敗は安全に片付けば GMU status=15、後片付け失敗は従来どおり8 / KeepCx。

診断は次の2つを追加した（どちらも REG_BINARY）。未記録は `0xFFFFFFFF` / `0xFFFFFFFFFFFFFFFF`、NTSTATUS の未実行は `STATUS_NOT_FOUND`。

```text
GpuGmuZ1Pas (592 bytes):
{ Step, FileSize, Header[13], Phdr[3][8], [4-byte alignment padding], MetadataPa (64-bit),
  MetadataBytes, TargetBytes, TargetReadback[4], InitSucceeded, Consumed, MetadataKept, Status,
  Call[4] }
Call (96 bytes each):
{ Function, ArgInfo, Args[3], Result[4], Session (all 64-bit),
  Calls, Interrupted, Busy, Completed (all ULONG) }
GpuGmuZ1 (1368 bytes):
{ Gpu (764-byte GpuGmuG5b layout), Reserved (ULONG, 0), Pas (592 bytes), Data12Before, Data12After }
```

- Call の順は IS_SUPPORTED / INIT_IMAGE / MEM_SETUP / AUTH_AND_RESET。Args は x2..x4、Result は raw x0..x3、Session は最後に返った x6。Completed は terminal の成功／負のエラーで1、未完了の正の戻りで0。InitSucceeded / Consumed / MetadataKept の初期値は0。
- Header の順は e_type / e_machine / e_version / e_entry / e_phoff / e_shoff / e_flags / e_ehsize / e_phentsize / e_phnum / e_shentsize / e_shnum / e_shstrndx。Phdr は ELF32 の8フィールドをそのまま保存する。
- Gpu の Data12Before / After は Z-1 では **データ[13]**、最外側の Data12Before / After が本来のデータ[12]。Gpu.Packet の先頭12 dwordが今回の ring（末尾1個は未使用）。Draw.Packet は未使用、Draw.Ib は再利用した G-5 IB。走査は ring[0..72] を除外し、対象は7687 dword。Cp.Reason=16 は PAS／ファイル／ブート内実行制限の失敗で、Pas.Status と Call を参照する。他の Reason は既存どおり。

| breadcrumb | 内容 |
|---|---|
| 0x430 | zap ファイルを読む前 |
| 0x1400 / 0x1405 | PAS 入口 / ブート内実行の権利取得 |
| 0x1401 | メタデータ確保・準備 |
| **0x1402 / 0x1403 / 0x1404** | **対象 map / 対象への最初の書き込み直前 / コピー・unmap 後** |
| 0x1420 / 0x1424 / 0x1428 / 0x142C | IS_SUPPORTED / INIT / MEM_SETUP / AUTH の直前（再開も同じ値） |
| 各 SMC の直前番号+1 / +2 | EBUSY の30 ms待ち前 / 成功結果の保存後 |
| 0x1500〜0x1507 | GX・旧状態・magic・CCU・global の記録 |
| 0x1508〜0x150B | PAS 後の CP 状態確認・準備、投入、fence、idle |
| 0x1510〜0x151C / 0x1520〜0x1524 | GX 診断 / magic・global 診断 |

ホスト用 shim には SMC の応答と予約ページの配列を用意した。ELF 改変の拒否、PAS の各段階の失敗、INTERRUPTED / EBUSY / WAITQ、INIT 成功後の保存失敗、コピー前の breadcrumb 失敗、再ロード後の再実行防止、PAS 成功後だけ WPTR=73 に進むこと、描画不一致・時間切れ・KeepCx のケースを追加した。テスト、ビルド、署名、配置、実機実行、版番号の変更は行っていない。

#### 9.21.25 v68 の結果（Z-1、2026-11-13）

v68（20.0.2.68、oem126）。ビルド修正は1点だけ行った。`epi_zap.cxx` の `PHYSICAL_ADDRESS high={0xFFFFFFFFFLL}` は共用体の先頭の `LowPart` に入って切り詰められ、C4838 になっていた。これを `QuadPart` への代入に直した。sys の逆アセンブルで `smc #0` が入っていることを確認した。a660_zap.elf は phone の `C:\Epinephrine\fw\` に置いた（SHA-256 一致）。phone を 17:44 に再起動したあと、EpiGpuProbe=0x3FFFFE80 を実行した。phone は落ちていない（LastBootUpTime は変わらず）。

- 全体：Step 0xFFFF、GpuGmuStatus 0xF（E_CP）、NtStatus 0xC0000185、KeepCx 0、DisableStatus 0、FaultStatus 0。GpuZapFwStatus 0、Len 0x37B8。
- G-5b は前回と同じで Checks 0xB / Reason 13 だった。GmuZ1CanFollow を満たしたので Z-1 に進んだ。
- **PAS：** Step 0x1420 で止まった。`IS_SUPPORTED`（x0=0x42000207、x1=1、x2=13）が1回で完了し、返り値は **x0=0、x1=0、x2=0、x3=0、x6=0** だった。期待値 x1=1 と違うので STATUS_IO_DEVICE_ERROR になった。INIT_IMAGE 以降は呼んでいない（Call[1..3] は 0xFF のまま）。metadata は確保しておらず、0x8B110000 にも書いていない。InitSucceeded・Consumed・MetadataKept はどれも 0。
- **GPU 側：** Z-1 の Reason は 16（PAS 失敗）。ring は 61/61 のままで、SET_SECURE_MODE は送っていない（期待どおり）。magic レジスタは G-5b の値を保っている（04100000 / DEAFBEAD / 1 / 0x81）。global fault は前後とも 0。

解釈：monitor は呼び出しを処理した（x0 が書き換わって 0 になった）が、「PAS 13 は非対応」と答えた。Linux の `qcom_scm_pas_supported()` なら false になる場合に当たる。考えられる原因は次の3つ。
1. この TZ では GPU の PAS ID が 13 ではない。
2. TZ が、HLOS カーネルから直接来た PIL 呼び出しを受け付けない。Windows では qcPILC が HypProtectionEnabled=1 で PIL を担っている。
3. この monitor では IS_SUPPORTED の返し方が違う。

区別するには、副作用のない問い合わせが必要になる。`QCOM_SCM_INFO_IS_CALL_AVAIL`（x0=0x42000601、x1=1、x2=0x42000207 などの関数 ID）、および phone で実際に動いている他の PAS ID に対する IS_SUPPORTED（ADSP 1、CDSP 18、WPSS 6、venus 9 など）を使う。どちらも GX を必要としない。

#### 9.21.26 Z-1b の提案：SCM の問い合わせだけを行う（文章仕様、未実装）

##### 追加で分かったこと

- **Windows の経路。** QcTrEE.sys（woa-kodiak の `Drivers\SOC\TrEE`）の SMC 呼び出しは RVA 0x1080 にあり、64 ビット版である。呼び出し元（RVA 0x1EBD4）は `x0 = 関数 ID | 0x40000000` を作る。たとえば 0x02000201 は 0x42000201 になる。これは std call の SMC64 で、私たちの Z-1 と同じ形である。`smc #0` のあと w0 が正なら同じ命令を再発行し、x1..x3 と x6 を返す。
- **qcPILC の順序。** qcPILC は `PAS_INIT_IMAGE` → 条件付きで `PAS_MEM_SETUP` → authenticate の順に送る（GX9 §3）。**IS_SUPPORTED は呼ばない。**
- **Windows では読み込みが成功している。** qcdxkm は PAS ID 13 と GFXSUC GUID で `qcdxkmsuc7325.mbn` を読み込ませる。このファイルは a660_zap.elf と本体が完全に一致し、違うのは署名だけである。GX18 の後のセッションでは、この読み込みが成功している。つまり、この TZ は少なくとも QcTrEE 経由の PAS 13 の INIT/AUTH を受け付けている。
- **Linux の例。** upstream の spacewar DT は `gpu_zap_shader`（a660_zap.mbn、gpu_zap_mem 0x8B71A000）を使う。Linux の `qcom_scm_pas_supported()` は、先に `__qcom_scm_is_call_available(PIL, IS_SUPPORTED)` で確かめてから IS_SUPPORTED を呼ぶ。そのため「IS_SUPPORTED という呼び出しが存在するか」と「PAS 13 に対応しているか」が別々に分かる。Z-1 は前者を確かめていなかった。

##### 目的

Z-1 で得た「x0=0、x1=0」が次のどれなのかを区別する。

1. IS_SUPPORTED が実装されておらず、意味のない 0 が返った。
2. PAS ID 13 だけが非対応。
3. HLOS からの PIL 呼び出しがすべて非対応扱いになっている（hyp や TZ の方針）。

ここで送るのは状態を変えない問い合わせだけである。INIT_IMAGE、MEM_SETUP、AUTH_AND_RESET は送らない。

##### 起動と前提

- 新しい probe bit を **bit30（0x40000000）単独**で割り当てる。他の bit と同時に指定されたら status 6 で拒否する。GX の連鎖には入れない。
- 実行は EpiGpuProbe を読んで 0 に戻し flush した直後に行い、GCC の map より前とする。GPU、GMU、SMMU には一切触らない。そのため実行前の再起動は不要である。また ZapOnce の対象外とする。
- 実行は PASSIVE_LEVEL で行い、Z-1 と同じ `EpiSmcInvoke` を使う。x6=x7=0 とし、x3..x5 も 0 にする。

##### 問い合わせの表（この順に1回ずつ）

| # | x0 | x1 | x2 | 意味 | 期待 |
|---|---|---|---|---|---|
| 0 | 0x42000601 | 1 | 0x02000601 | IS_CALL_AVAIL（自分自身）。SMC 経路の確認 | x0=0、x1=1 |
| 1 | 0xC2000601 | 1 | 0x02000601 | 0 と同じ問い合わせを fast call で送る。Linux の規約判定と同じ形 | x0=0、x1=1 |
| 2 | 0x42000601 | 1 | 0x02000207 | PIL IS_SUPPORTED が存在するか | ? |
| 3 | 0x42000601 | 1 | 0x02000201 | PIL INIT_IMAGE が存在するか | ? |
| 4 | 0x42000601 | 1 | 0x02000202 | PIL MEM_SETUP が存在するか | ? |
| 5 | 0x42000601 | 1 | 0x02000205 | PIL AUTH_AND_RESET が存在するか | ? |
| 6〜11 | 0x42000207 | 1 | 1、18、6、4、9、13 | IS_SUPPORTED。順に ADSP、CDSP、WPSS、MPSS、venus、GPU | ? |

`IS_CALL_AVAIL` の x2 は Linux と同じく `SMC_FNID(svc,cmd) | (SIP << 24)` とする。0x40000000 や 0x80000000 の bit は付けない。

##### 再試行

- x0=1（INTERRUPTED）のときは、Z-1 と同じく、返った x6 を使い x0=1 で再開する。合計1024回で止める。
- x0=−12（EBUSY）のときは、30 ms 待って最大20回まで再試行する。
- それ以外の値は、そのまま記録して次の行へ進む。負の値も含む。

一つの行が失敗しても、残りの行は続けて実行する。どの行も状態を変えないからである。

##### 記録

- **breadcrumb：** 各 SMC の直前に `EpiGpuProbeStep = 0x1600 + #` を書いて flush する。終了したら 0xFFFF にする。
- **EpiDiag `GpuZapQuery`（REG_BINARY）：** 先頭に ULONG Count と ULONG Status を置き、その後に各行 64 B の記録を続ける。1行の中身は次のとおり。
  - ULONGLONG Function, Arg, X0, X1, X2, X3, X6（7×8 = 56 B）
  - ULONG Calls
  - ULONG Flags（bit0 Interrupted あり、bit1 Busy あり、bit2 上限で停止）

  12行で 8 + 768 = **776 B** になる。
- **保存の時機：** 各 SMC のあとで逐次保存し、flush もする。途中で止まった場合も、そこまでの記録が残るようにする。

##### 結果の読み方

| 観測 | 判断 | 次 |
|---|---|---|
| 0 または 1 が x1≠1 | 私たちの SMC の出し方がずれている（あるいは filter されている） | 呼び出し規約と trampoline を見直す |
| 2 が x1=0、3〜5 が x1=1 | IS_SUPPORTED が存在しない。Z-1 の 0 は意味のない値だった | Z-1c：qcPILC と同じく IS_SUPPORTED を省き、INIT から始める |
| 2〜5 が x1=1、6〜10 のどれかが x1=1、11 が x1=0 | PAS 13 だけが HLOS に非対応 | Windows の GFXSUC との違いを調べる（qcPILC が INIT 前に行う登録処理など） |
| 2〜5 が x1=1、6〜11 がすべて x1=0 | HLOS 側からの PAS がすべて非対応と答える（hyp や TZ の方針） | IS_SUPPORTED の答えを信頼せず、Z-1c で INIT を1回だけ試すかどうかを決める |
| 3〜5 のどれかが x1=0 | その経路は直接の SMC では使えない | QcTrEE PassThrough 経由（qcPILC の IOCTL）を検討する |

#### 9.21.27 Z-1b の実装（実機未実行）

- `EPI_ZAP_PROBE_QUERY=0x40000000`（bit30）を単独 probe として追加した。他のビットとの組み合わせは status=6。最初に EpiGpuProbe を0に戻して flush し、その失敗は status=7 で停止する。問い合わせへの分岐は GPU_CC のリソース確認、ファームウェア読み込み、GCC / GPU_CC の map、CX 窓より前。GPU / GMU / SMMU、ZapOnce、Z-1 の所有権には触れない。
- `epi_zap.cxx` の `EpiZapQuery` が、§9.21.26 の12行をその順番で送る。使う関数 ID は `0x42000601` / `0xC2000601` / `0x42000207` だけ。IS_CALL_AVAIL の引数は fast / 64-bit のビットなしの `0x0200xxxx`。INIT_IMAGE / MEM_SETUP / AUTH_AND_RESET そのものは呼ばない。x1=1、x2 が表の引数、初回と EBUSY 再送時の x3..x7 はすべて0。
- 各 SMC の直前に `0x1600+行番号` を保存・flush する。INTERRUPTED の再開も同じ breadcrumb。返るたびに raw x0..x3 / x6、Calls、Flags を更新し、`GpuZapQuery` 全体を保存・flush してから次へ進む。SMC を出す前の初期スナップショットと、最後のスナップショットも保存する。終了の breadcrumb は `0xFFFF`。
- INTERRUPTED は x0=1、返された x6 と元の引数で再開し、合計1024回でその行を終える。EBUSY は30 ms待って元の std / fast call を最大20回再試行する（初回込み21回）。上限でも次の行を実行する。それ以外の戻り値は、負の値や WAITQ_SLEEP を含め、そのまま記録して次の行へ進む。x1 の値に成功／失敗の判定を追加しない。
- SMC の raw な負の戻り値は問い合わせの観測結果であり、probe 自体の失敗にはしない。保存・flush・SMC 発行の失敗では、それ以降の SMC を出さず停止する。再試行上限やこれらの失敗は診断 Status に最初の NTSTATUS を保存する。GpuProbeStatus は全行が通常に記録できたら0、問い合わせの上限／保存／発行の失敗なら9。Count と行ごとの Flags も合わせて読む。

診断 `GpuZapQuery` は REG_BINARY、**776バイト**。§9.21.26 の ABI そのまま。

```text
{ Count (ULONG), Status (ULONG, NTSTATUS bits), Row[12] }
Row (64 bytes):
{ Function, Arg, X0, X1, X2, X3, X6 (all ULONGLONG), Calls, Flags (ULONG) }
```

- Count は「少なくとも1回の SMC が返った行の数」。再開中でもその行を含めるので、Calls / Flags と併読する。全12行から結果を得たときに12。
- Function / Arg は元の問い合わせ、X0..X6 はその行の最後の raw な戻り値。再開中の X0=1 や EBUSY の中間結果も逐次保存する。未実行の raw な値は `0xFFFFFFFFFFFFFFFF`、Calls / Flags の初期値は0。
- Flags は bit0=INTERRUPTED あり、bit1=EBUSY あり、bit2=上限で終了。Status=0 は保存・発行・再試行上限の問題なしという意味で、全 PAS が対応しているという意味ではない。上限に到達した行の後も実行するため、Count=12 と Status 非0 は両立する。

ホスト用 peer と試験ケースに、12行の関数 ID / 引数 / ゼロのレジスタ、1 SMC ごとの保存、fast call、負／正の予期しない戻り値からの続行、INTERRUPTED の x6 引き継ぎ、EBUSY の再送、両方の上限から次の行への続行、breadcrumb / 保存の失敗による停止、ZapOnce が残った状態での問い合わせを追加した。テスト、ビルド、配置、実機実行は行っていない。

#### 9.21.28 v69 の結果（Z-1b、2026-11-13）

v69（20.0.2.69、oem127）。ビルド修正はなかった。再起動はせず（Z-1 と同じ 17:44 の起動のまま）、EpiGpuProbe=0x40000000 を実行した。結果は Step 0xFFFF、GpuZapQuery は 776 B で、Count 12、Status 0。phone は落ちていない。すべての行で Calls は 1、Flags は 0（INTERRUPTED も EBUSY もなし）だった。

| # | 問い合わせ | x0 | x1 |
|---|---|---|---|
| 0 | IS_CALL_AVAIL(0x02000601)、std | 0 | **1** |
| 1 | 同、fast | 0 | **1** |
| 2 | IS_CALL_AVAIL(PIL IS_SUPPORTED) | 0 | **1** |
| 3 | IS_CALL_AVAIL(PIL INIT_IMAGE) | 0 | **1** |
| 4 | IS_CALL_AVAIL(PIL MEM_SETUP) | 0 | **1** |
| 5 | IS_CALL_AVAIL(PIL AUTH_AND_RESET) | 0 | **1** |
| 6〜11 | IS_SUPPORTED(1 / 18 / 6 / 4 / 9 / 13) | 0 | **0（全部）** |

x2、x3、x6 はすべて 0 だった。

解釈：
- 直接 SMC を出す経路は正しく、std call でも fast call でも monitor に届いている。PIL の4つのサービスも存在すると答えている。
- それでも IS_SUPPORTED は、**phone で実際に動いている ADSP・CDSP・WPSS・MPSS を含め、すべての PAS ID に 0 を返す。**

したがって、§9.21.26 の表の4行目（PAS 13 だけが非対応なのではなく、HLOS からの問い合わせにはすべて非対応と答える方針）に当たる。Windows の qcPILC が IS_SUPPORTED を呼ばずに INIT から始めること、そしてその経路で GFXSUC の読み込みが成功していることと矛盾しない。**この TZ では IS_SUPPORTED の答えは判断材料にならない。**

次の選択肢（Z-1c）は、IS_SUPPORTED の結果を「記録するだけで止めない」ようにして、INIT_IMAGE を1回だけ試すことである。INIT は TZ の PAS 13 の状態を変えるので、失敗した後の再試行は再起動後とし、ZapOnce と metadata の保持規則は Z-1 のまま使う。Linux の upstream は PAS 13 の zap 領域に 0x8B71A000 を使い、Windows は 0x8B110000 を使う。どちらを MEM_SETUP に渡すかは Z-1 のまま 0x8B110000 とする（0x8B71A000 は qcPILC の DHMS 範囲の中にある）。

#### 9.21.29 Z-1c の実装（実機未実行）

- bit29 / `EpiGpuProbe=0x3FFFFE80` の意味を Z-1c に置き換えた。IS_SUPPORTED（Call[0]）は、再開・再試行を終えて **x0=0 なら x1 に関係なく続行**する。raw x1 は変更せず記録する。負のエラー、未完了の正の戻り、INTERRUPTED / EBUSY の上限など、x0=0 に到達しなかった場合は従来どおり停止する。
- `GmuZ1PasSucceeded` も Call[0] は Completed=1 / x0=0 だけを要求する。Call[1..3]（INIT / MEM_SETUP / AUTH）は Completed=1 / x0=0 / x1=0 のまま。IS_SUPPORTED の x1 を無視したことで、他の PAS の判定は緩めない。
- `EPI_ZAP_TRACE` の **offset 156 の旧 padding 4バイト**を `ULONG SupportX1Ignored` とした。ローダー開始時は0、IS_SUPPORTED が x0=0 で完了して x1 を使わずに続行するときに1。元から x1=1 だった場合も、同じ判定規則を適用した印として1になる。次段階の前に trace とともに保存・flush する。旧 Z-1 の記録や PAS 未到達の snapshot は、この位置が `0xFFFFFFFF`。
- `GpuGmuZ1Pas` は **592バイトのまま**。MetadataPa は offset 160、Call 配列は offset 208 のままで、後続の全フィールドは動かさない。`GpuGmuZ1` も1368バイトのまま（Pas の開始は offset 768、印の位置は全体の offset 924）。サイズと主要 offset は static_assert で確認する。Z-1b の問い合わせと776バイトの診断には変更しない。
- ZapOnce、INIT 成功後の Consumed、未完了時の metadata 保持、MEM_SETUP の `0x8B110000 / 0x1000`、コピー直前 `0x1403` の breadcrumb / flush、PAS 成功後だけ SET_SECURE_MODE を送る規則は変更していない。

追加したホスト試験ケースは、IS_SUPPORTED の x1=0 / 2 / `0xFFFFFFFFFFFFFFFF` で INIT〜AUTH まで進み、印と raw x1 を保持すること、GmuZ1PasSucceeded の Call[0] と Call[1..3] の条件の違い、x0 の負のエラー・未完了・再試行上限で INIT を送らないこと、x1=0 で INIT 成功後に AUTH が失敗したときも Consumed と再実行防止を維持すること、実行全体が WPTR=73 まで進むこと。テスト、ビルド、配置、版番号変更、実機実行は行っていない。

実行は GX を使うため、次の試験も必ず端末を再起動してから行う。INIT が成功した後に AUTH などで失敗した場合も、TZ に PAS 13 の状態が残るため、同じ起動中には再試行せず、次は再起動後とする。

#### 9.21.30 v70 の結果（Z-1c、2026-11-13）：zap 成功、最初の画素

v70（20.0.2.70、oem128）。ビルド修正はなかった。phone を 19:32 に再起動したあと、EpiGpuProbe=0x3FFFFE80 を実行した。**GpuGmuStatus 0、NtStatus 0**。KeepCx 0、DisableStatus 0、FaultStatus 0 で、phone は落ちていない。

**PAS（GpuGmuZ1Pas、592 B）：** Step 0x142E（AUTH の成功を保存したところ）、SupportX1Ignored 1、Status 0。

| Call | x0 | x1 | Calls / Interrupted / Busy / Completed |
|---|---|---|---|
| IS_SUPPORTED | 0 | 0（無視） | 1 / 0 / 0 / 1 |
| INIT_IMAGE（metadata PA 0x2_7FF96000） | 0 | 0 | **6 / 5** / 0 / 1 |
| MEM_SETUP（0x8B110000、0x1000） | 0 | 0 | 1 / 0 / 0 / 1 |
| AUTH_AND_RESET | 0 | 0 | 1 / 0 / 0 / 1 |

- INIT_IMAGE は INTERRUPTED（x0=1）を5回返し、6回目で完了した。session ID（x6）は 0 のままだった。この再開の処理が必要だったことが実機で確かめられた。
- 0x8B110000 への書き込みの読み返しは 016DC009 880B01EE B8090071 A8000071 で、ELF の先頭4語と一致した。InitSucceeded 1、Consumed 1、MetadataKept 0（すべて完了したので metadata は解放した）。

**描画（GpuGmuZ1、1368 B）：** SET_SECURE_MODE 0 のあと、G-5 の IB2 をもう一度実行した。

- Reason 0、Status 0、**Checks 0x1F**（PAS 成功、CP idle、CAFE000B、画素、sentinel）。
- WPTR、RPTR、shadow はすべて 73。data[13]=0xCAFE000B。
- **PixelMatches 256 / 256、値は 0x78563412**、PixelFirstBad なし、SentinelMatches 16 / 16。
- magic レジスタは 04100000 / DEAFBEAD / 1 / 0x81 のまま、global fault は前後とも 0。

**結論：** G-5 と G-5b で画素が出なかった原因は secure mode だった。zap を PAS で読み込み、`CP_SET_SECURE_MODE 0` を送ると、CP_BLIT による 16×16 RGBA8 の塗りつぶしが私たちの context bank を通ってメモリに書かれた。これは Epinephrine で GPU が初めて描いた画素である。この TZ の IS_SUPPORTED は、どの PAS ID にも 0 を返すので判断材料にならない（§9.21.28）。

#### 9.21.31 S-1 の提案：compute シェーダ1回で1語を書く（文章仕様、未実装）

##### 方針

最初のシェーダは、グラフィックス用のパイプライン（VS/FS、VFD、VPC、RAS、RB）を使わない compute にする。1 workgroup・1 invocation が、即値で作った 64 ビットのアドレスに `stg`（global store）で1語を書く。

この形だと、定数、IBO、texture、sampler、private memory がどれも要らない。必要なのは、シェーダの命令を読み込むことと、CS の設定と、dispatch だけである。

手本にしたのは Mesa の computerator（`src/freedreno/computerator/a6xx.cc` の `cs_program_emit` と `a6xx_emit_grid`）。turnip の `r3d_common` も参考にした（instrlen 1、constlen 4 の最小構成）。

**位置づけ：** Z-1c（PAS → SET_SECURE_MODE 0）が成功した後にだけ実行する。magic レジスタは G-5b で設定済みのものを使う。

##### probe bit

- **bit31（0x80000000）** を使い、bit29 を前提にする。実行値は **0xBFFFFE80** で、bit30（Z-1b、単独専用）は含めない。
- bit31 を使うと EpiGpuProbe の bit は残らない。次の段階からは、別の値（たとえば EpiGpuProbe2）を使う方式に移る必要がある。
- 実行条件：Z-1c の Checks が 0x1F で、Reason 0、WPTR 73、data[13]=0xCAFE000B であること。満たさなければ Reason 8 として送らない。

##### メモリ（すべて既存の ring 領域 0x70010000〜0x70017FFF。新しい map は作らない）

| IOVA | 大きさ | 内容 |
|---|---|---|
| 0x70016300 | 53 dw | IB4（下の表） |
| 0x70016800 | 32 dw（128 B） | シェーダ（16命令。instrlen=1 は16命令＝128 B が単位） |
| 0x70017038 | 1 dw | data[14]。投入前に 0xFFFFFFFF、期待値 0xCAFE000C |
| 0x70017C00 | 16 dw | 出力。投入前に CPU が 0xFFFFFFFF で埋める。期待値は [0]=0xC0DE5EED、[1..15]=0xFFFFFFFF |

##### シェーダ（a6xx ir3。各命令は64ビットで、下位 dword が先）

| # | 命令 | 下位 dword | 上位 dword |
|---|---|---|---|
| 0 | `mov.u32u32 r0.x, 0x70017C00` | 0x70017C00 | 0x204CC000 |
| 1 | `mov.u32u32 r0.y, 0` | 0x00000000 | 0x204CC001 |
| 2 | `mov.u32u32 r1.x, 0xC0DE5EED` | 0xC0DE5EED | 0x204CC004 |
| 3 | `(rpt5)nop` | 0x00000000 | 0x00000500 |
| 4 | `stg.u32 g[r0.x], r1.x, 1` | 0x01800008 | 0xC0C60100 |
| 5 | `end` | 0x00000000 | 0x03000000 |
| 6〜15 | `nop`（128 B まで埋める） | 0 | 0 |

符号化の根拠は Mesa `src/freedreno/isa/ir3-cat1.xml`（mov-immed）、`ir3-cat6.xml`（stg）、`ir3/tests/disasm.c` である。

- **mov-immed：** 下位32ビットが即値。bit32..39 が DST（レジスタ番号×4＋成分）、bit46..48 が DST_TYPE、bit50..52 が SRC_TYPE（u32=3）、bit53..54 が `10`、bit61..63 が `001`。試験の `mov.s16s16 hr1.y, -1` = `20510005_0000ffff` と、`mov.f32f32 r0.x, c8.x` = `20244000_00000020` で確かめた。
- **stg：** bit1..8 が SRC3（値のレジスタ）、bit23 が 1、bit24..26 が SIZE、bit32..39 が OFF_LO、bit40 が 1、bit41..48 が SRC1（アドレスの組の先頭）、bit49..51 が TYPE、bit54..58 が `00011`、bit61..63 が `110`。試験の `stg.s32 g[r0.z], r8.y, 3` = `c0ca0500_03800042` から TYPE を 5→3 に変え、レジスタを r0.x / r1.x に置き換えた。
- **アドレス：** `g[r0.x]` は r0.x（下位）と r0.y（上位）の組を 64 ビットのアドレスとして使う（computerator の `stg_ldg_offset.asm` と同じ）。
- **nop：** mov から stg までの間の待ちは computerator の例と同じく `(rpt5)nop` とする（`(rpt2)nop` = `00000200_00000000` から類推）。

##### IB4（0x70016300、53 dw）

packet の header は G-5 と同じ規則で作り、机上試験で照合する。pkt4 で書くレジスタは、すべて新しい Mesa の a6xx.xml でオフセットを確認した。

| 順 | packet | レジスタ / opcode | 値 | 意味 |
|---|---|---|---|---|
| 1 | pkt4 ×1 | SP_MODE_CONTROL 0xAB00 | 0x5 | CONSTANT_DEMOTION、ISAMMODE_GL |
| 2 | pkt4 ×1 | SP_FLOAT_CNTL 0xAE04 | 0 | |
| 3 | pkt4 ×1 | HLSQ_INVALIDATE_CMD 0xBB08 | 0xBF | VS..CS の state と GFX_IBO（computerator と同じ） |
| 4 | pkt4 ×1 | HLSQ_CS_CNTL 0xB987 | 0x101 | constlen 4（vec4、shr2 で 1）、ENABLED |
| 5 | pkt4 ×2 | SP_CS_CONFIG 0xA9BB、SP_CS_INSTRLEN 0xA9BC | 0x100、1 | ENABLED のみ（NIBO / NTEX / NSAMP は 0） |
| 6 | pkt4 ×1 | SP_CS_CTRL_REG0 0xA9B0 | 0x80000100 | MERGEDREGS、FULLREGFOOTPRINT 2（r0..r1）、HALF 0、THREAD64、BRANCHSTACK 0 |
| 7 | pkt4 ×1 | SP_CS_UNKNOWN_A9B1 | 0x41 | SHARED_SIZE 1、UNK6 |
| 8 | pkt4 ×1 | HLSQ_CS_UNKNOWN_B9D0 | 0x41 | gen4 は has_lpac なので必要 |
| 9 | pkt4 ×2 | HLSQ_CS_CNTL_0 0xB997、_1 0xB998 | 0xFCFCFCFC、0xFC | sysval は使わない（すべて r63.x）、THREAD64 |
| 10 | pkt4 ×2 | SP_CS_CNTL_0 0xA9C2、_1 0xA9C3 | 0xFCFCFCFC、0xFC | gen4（LPAC）用に同じ値を入れる |
| 11 | pkt4 ×3 | SP_CS_OBJ_FIRST_EXEC_OFFSET 0xA9B3、SP_CS_OBJ_START 0xA9B4/5 | 0、0x70016800、0 | |
| 12 | pkt4 ×1 | SP_CS_IBO_COUNT 0xAA00 | 0 | |
| 13 | pkt7 0x34 ×3 | CP_LOAD_STATE6_FRAG | 0x00760000、0x70016800、0 | ST6_SHADER、SS6_INDIRECT、SB6_CS_SHADER、NUM_UNIT 1 |
| 14 | pkt7 0x65 ×1 | CP_SET_MARKER | 8 | RM6_COMPUTE |
| 15 | pkt4 ×7 | HLSQ_CS_NDRANGE_0..6 0xB990 | 3、1、0、1、0、1、0 | KERNELDIM 3、localsize 1×1×1、globalsize 1×1×1、offset 0 |
| 16 | pkt4 ×3 | HLSQ_CS_KERNEL_GROUP_X/Y/Z 0xB999 | 1、1、1 | |
| 17 | pkt7 0x33 ×4 | CP_EXEC_CS | 0、1、1、1 | 1×1×1 workgroup |
| 18 | pkt7 0x26 ×0 | CP_WAIT_FOR_IDLE | | |

合計は 2+2+2+2+3+2+2+2+3+3+4+2+4+2+8+4+5+1 = **53 dw**。

##### ring（WPTR 73 → 82）

```
CP_INDIRECT_BUFFER（G-5b と同じ header）, 0x70016300, 0, 53
CP_EVENT_WRITE（0x70460004）, 4 (CACHE_FLUSH_TS), 0x70017038, 0, 0xCAFE000C
```

CACHE_FLUSH_TS は UCHE も flush するので、stg の書き込みはこの後でメモリに出ている。その後に CPU が非キャッシュの map で読む。

##### 投入前の CPU 処理

1. IB4 とシェーダを書き、出力 16 dw と data[14] を 0xFFFFFFFF にする。
2. barrier を置いてから IB4 とシェーダを読み返し、trace に記録する。
3. G-5b と同じく MaskBefore と前段の状態を確かめる。具体的には ring[0..72] の内容と、WPTR・RPTR・shadow がすべて 73 であること。

##### 待ちと判定

fence（CAFE000C）と idle の待ちは、G-5 と同じ関数と時間上限を使う（WPTR 82、エラー bit も同じ）。

Checks の各 bit：
- 1：Z-1c が成功している
- 2：CP が idle で、WPTR・RPTR・shadow が 82、エラーの割り込みがなく、RBBM が busy でない
- 4：data[14] が 0xCAFE000C
- 8：出力[0] が 0xC0DE5EED
- 16：出力[1..15] がすべて 0xFFFFFFFF

期待値は 0x1F。

##### 記録（EpiDiag `GpuGmuS1`、REG_BINARY）

- 前段の要約：Z-1c の Checks と Reason
- IB4（53 dw）とシェーダ（32 dw）の読み返し
- 出力 16 dw と data[14] の投入前後の値
- G-5 と同じ CP / RBBM の診断値：CpHwFault、CpInterrupt、CpProtect、CpStatus1、IbBase と Remaining、RBBM_STATUS、INT_STATUS、CX busy
- global fault と context bank の fault（FSR / FAR / FSYNR）
- ring 領域の走査：0xC0DE5EED の個数と最初の位置。除外する範囲は、既存のものに加えて 0x6300〜0x63FF、0x6800〜0x687F、0x7C00〜0x7C3F

breadcrumb は 0x1700 番台とする。G-5b と同じく、各段階の直前に guard を置く。

##### 結果の読み方

| 観測 | 判断 |
|---|---|
| Checks 0x1F | compute シェーダが動いた。次はグラフィックスのシェーダ（VS/FS で四角形を1枚） |
| CP が EXEC_CS で止まる（RPTR が 82 に届かず、IbRemaining が残る） | SP/HLSQ の設定が足りない。CP_STATUS と RBBM_STATUS の busy の bit から、どのブロックかを絞る |
| idle になるが出力が 0xFFFFFFFF のまま | シェーダが動いていない、あるいは stg の書き込みがどこにも届いていない。走査で別の場所に値がないかを見る。fault があれば FAR を見る |
| 出力が別の場所に出る | アドレスの組（r0.y）か OFF の符号化の誤り |
| context bank の fault（FAR が 0x70016800 付近） | シェーダの命令を読む経路（instruction fetch の属性、XN）の問題。epi_smmu の leaf は実行可能として作っている |

#### 9.21.32 S-1 の実装（実機未実行）

- bit31（`EPI_GMU_PROBE_S1=0x80000000`）を追加した。実行値は `0xBFFFFE80`。bit29 とその全前提を要求し、ワンショット解除にも含める。bit30 を含めると従来の単独問い合わせの検査で status=6 となる。既存モードの意味は変更しない。
- 同じ OOB の中で Z-1c の後に実行する。Z-1c の Cp.Status が成功、Reason=0、Checks=`0x1F`、WPTR=73、データ[13]=`0xCAFE000B` のときだけ S-1 を呼ぶ。それ以外は Cp.Reason=8 として未投入。S-1 の入口でも hardware RPTR / WPTR / shadow=73、ring[0..72]、既存の3個の IB、データ[13]、MASK=0 を再確認する。前提確認を準備より先に行い、不整合があれば IB・出力を変更しない。
- IB4 は ring+0x6300 に53 dword、シェーダは ring+0x6800 に32 dword（16命令、128バイト）。§9.21.31 の6命令を下位 dword 先で配置し、残り10命令は0の nop。出力16語とデータ[14] を `0xFFFFFFFF` にし、メモリバリアのあと IB・シェーダ・追加 ring パケットを読み返して記録する。IB / シェーダの読み返しが準備した値と違えば投入しない。
- IB の18パケットは仕様の順序と値を使う。pkt4 / pkt7 の header は parity を含めて静的に照合した。ring[73..81] には IB 呼び出しと IRQ なしの CACHE_FLUSH_TS を置き、WPTR=82 に進める。GPU メモリ確保、SMMU のマッピング／属性、SQE の再起動は追加しない。CPU が読む MMIO は既存の先頭・CP の2ページだけで、SP / HLSQ の設定は CP の IB が行う。
- fence / idle は既存の待ちを使う（最大2 msの fence 再送、最大1秒の idle）。MASK は投入・再送前にも0を確認し、書かない。Checks は仕様の5ビットで全成功=`0x1F`。global fault は読み取りと記録のみ。失敗時も安全な範囲で診断し、最初の Reason を保持して既存の OOB 解除、slumber、reset、後片付けへ進む。安全に片付いた S-1 の失敗は GMU status=15、片付け失敗は8 / KeepCx。
- ring 走査は `0xC0DE5EED` の個数と最初のバイト位置を記録する。除外はバイトの半開区間 `[0,0x148)`、`[0x6000,0x6240)`、`[0x6300,0x6400)`、`[0x6800,0x6880)`、`[0x7000,0x7040)`、`[0x7400,0x7840)`、`[0x7C00,0x7C40)`。対象は7566 dword。シェーダ内の即値や正しい出力を範囲外の書き込みとして数えない。走査の結果自体は成功条件には追加しない。

`GpuGmuS1` は REG_BINARY、**756バイト（ULONG 189個）**。既存 ABI は変更しない。

```text
{ Cp (140-byte GpuGmuG2 layout), ZChecks, ZReason,
  Packet[9], Ib[53], Shader[32], OutputBefore[16], OutputAfter[16], Data14Before, Data14After,
  CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining,
  GlobalStatus[2], GlobalBefore[4], GlobalAfter[4],
  MaskBefore, MaskAtSubmit, MaskAfter, ScanCount, ScanFirst, ScanDwords, Checks, Prepared }
```

- ZChecks / ZReason は前段 Z-1c の要約。Checks の bit0 は前段の成功、bit1 は idle・RPTR / WPTR / shadow=82・エラーなし、bit2 はデータ[14]、bit3 は出力[0]、bit4 は出力[1..15]。前段が通った時点で bit0 を立てるので、S-1 が map や前提確認で止まった場合もその事実が残る。
- Cp は既存と同じ context bank の FaultStatus / FSR / FAR / FSYNR と CP 状態を持つ。SQE の前後と Cp.Packet は未使用、SqeWritten=0。Global の順は sGFSR / sGFSYNR0 / 1 / 2。未記録は `0xFFFFFFFF`、未実行の NTSTATUS は `STATUS_NOT_FOUND`、Checks / Prepared の初期値は0。ScanFirst は ring 内バイト位置で、一致なしは `0xFFFFFFFF`。
- OutputBefore と Data14Before は CPU が準備した目印、OutputAfter と Data14After が待ち終えた後の値。シェーダの機械語と実機での動作はまだ未検証で、ホスト peer は ISA を実行せず、制御の流れと記録を検査するための応答だけを模擬する。

| breadcrumb | 内容 |
|---|---|
| 0x1700 / 0x1701 | 既存2ページの map / 前段の状態と MASK |
| 0x1702 | 元の global fault |
| 0x1703 | IB・シェーダ・出力・追加 ring の準備と読み返し |
| 0x1704 | MASK 再確認、WPTR=82 |
| 0x1705 / 0x1706 | fence / idle 待ち |
| 0x1710〜0x171B | RPTR、WPTR、HW_FAULT、CP_INT、PROTECT、STATUS_1、RBBM、INT0、IB1_BASE下位／上位、IB1_REM_SIZE、MASK |
| 0x1720 | 後の global fault |

ホスト試験ケースに、準備内容と出力、各成功条件の不成立、走査の境界、fence 再送・上限、idle の各条件、エラー割り込みと hang、breadcrumb / map / GX / 前提 / MASK の失敗、最初の Reason の保持、Z-1c が失敗した場合の未投入、従来モードで未実行となること、KeepCx 時のシェーダ・出力保持を追加した。テスト、ビルド、配置、実機実行、版番号変更は行っていない。GX を使う試験なので、実行前には従来どおり端末の再起動と実行確認を行う。

#### 9.21.33 v71 の結果（S-1、2026-11-13）：最初のシェーダが動いた

v71（20.0.2.71、oem129）。ビルド修正はなかった。phone を 19:58 に再起動したあと、EpiGpuProbe=0xBFFFFE80 を実行した。**GpuGmuStatus 0、NtStatus 0**。KeepCx 0、DisableStatus 0、FaultStatus 0 で、phone は落ちていない。前段の Z-1c は今回も PAS が成功している（Step 0x142E、Status 0）。

**GpuGmuS1（756 B）：**
- Cp：Attempted 1、Reason 0、Status 0。WPTR は 0x49 → 0x52（73 → 82）、RPTR と shadow も 82。RBBM_STATUS 1、INT_STATUS 0、CP_HW_FAULT 0。
- ZChecks 0x1F、ZReason 0。
- Packet、IB4（53 dw）、シェーダ（32 dw）の読み返しは、すべて書いた値と一致した。
- **出力[0] = 0xC0DE5EED、出力[1..15] = 0xFFFFFFFF**、data[14] = 0xCAFE000C。
- CP_INTERRUPT、CP_PROTECT、CP_STATUS_1 は 0。IB1_BASE は 0x70016300、IB1_REM_SIZE は 0。
- global fault は前後とも 0、MASK は 0 / 0 / 0。
- 走査では 7566 dw の中に 0xC0DE5EED は 0 個だった（決めた場所以外には書いていない）。
- **Checks 0x1F**、Prepared 1。

**結論：** 手で符号化した ir3 のシェーダ（mov ×3、`(rpt5)nop`、`stg.u32`、`end`）を、SP が私たちの context bank を通して読み込んで実行した。`stg` が 64 ビットのアドレス 0x70017C00 に1語を書き、それが CACHE_FLUSH_TS でメモリに出た。これは Epinephrine で初めて動いたシェーダである。CS の設定（§9.21.31 の IB4）は、gen4 の LPAC 用レジスタを含めて足りていた。命令の符号化、instrlen=1、constlen 4 の最小構成も正しかった。

次の候補は、グラフィックスのシェーダで四角形を1枚描くこと（VS/FS、VFD、VPC、RAS、RB、sysmem の描画）。probe の bit がなくなったので、EpiGpuProbe2 などの新しい方式も同時に決める必要がある。

#### 9.21.34 R-1 の提案：VS/FS で四角形を1枚描く（文章仕様、未実装）

##### 方針

最初のグラフィックス描画は、16×16 画素の RGBA8 の描画先に、8×8 画素の四角形を1枚描く。sysmem に直接描き（GMEM とビン分割は使わない）、深度、ステンシル、ブレンド、texture、varying、定数は使わない。

- **VS：** ALU 命令を使わない。頂点の位置（vec4 の float）は VFD（頂点 fetch）が r0.xyzw に直接入れ、VS はそれをそのまま位置として出す。シェーダは `nop` と `end` だけ。
- **FS：** 即値の `mov` 4個で色を r0.xyzw に作り、`end` する。S-1 で動いた `mov.u32u32` と `(rpt5)nop` と `end` の符号化だけを使う。
- **図形：** turnip の `r3d_*`（clear / blit）と同じく `RECTLIST`（2頂点で矩形）を使う。GRAS_CL_CNTL で clip と viewport 変換と透視除算を止め、頂点座標をそのまま画素座標として使う。
- 手本は Mesa turnip（AOSP ミラーの main）：`tu_clear_blit.cc` の `r3d_common` / `r3d_setup` / `r3d_dst_buffer` / `r3d_run`、`tu_cmd_buffer.cc` の `tu6_init_static_regs` / `tu6_init_hw` / `tu6_sysmem_render_begin`、`tu_shader.cc` の `tu6_emit_xs` / `tu6_emit_vs` / `tu6_emit_fs` / `tu6_emit_fs_inputs` / `tu6_emit_fs_outputs` / `tu6_emit_vfd_dest`、`tu_pipeline.cc` の `tu6_emit_xs_config` / `tu6_emit_vpc` / `tu6_setup_streamout` / `tu6_emit_vertex_input`。a635 は `CHIP == A6XX`、`a6xx_gen4` の経路をとる。
- レジスタのオフセットとビットは、すべて新しい Mesa の a6xx.xml（A6XX の variant）で確かめた。IB の pkt4 で書く 190 個のレジスタは、§9.19.2 の a660 の CP_PROTECT 表（41項目、項目40は末尾まで）のどの範囲にも入らないことを機械的に確かめた。0xAE02（SP_NC_MODE_CNTL）、0xB604、0x8E00、0xBE02/03 は保護されているので、隣の番地を書くときも pkt4 の範囲に含めない。

**位置づけ：** S-1 が成功した後に、同じ OOB の中で続けて実行する。G-5b の magic レジスタ（0x8E04 / 0x8E01 / 0xE12）と RB_CCU_CNTL（0x10000000、sysmem）はすでに入っているので、そのまま使う。0xE19（UCHE_CLIENT_PF）は今回も書かない。

##### probe（新しい EpiGpuProbe2）

EpiGpuProbe の 32 bit はすべて使った。そこで、同じ Device Parameters キーに **EpiGpuProbe2**（REG_DWORD）を新しく作る。

- **bit0（0x1）= R-1。** EpiGpuProbe が **0xBFFFFE80**（S-1 まで全部）で、EpiGpuProbe2 が **0x1** のときだけ実行する。
- EpiGpuProbe2 が 0 か、値がないときは、従来の動作をまったく変えない。
- EpiGpuProbe2 に未定義の bit があるとき、または EpiGpuProbe が 0xBFFFFE80 でないのに bit0 が立っているときは、何も実行しない（従来の不正な組み合わせと同じ扱いで status=6）。
- 読むタイミングと一回限りの解除は EpiGpuProbe と同じにする。EpiGpuProbe を消すときは EpiGpuProbe2 も消す。
- 以後の段階は EpiGpuProbe2 の bit1, bit2, … を順に使う。
- 実行条件：S-1 の Checks が 0x1F で、Reason 0、WPTR 82、data[14]=0xCAFE000C、S-1 の出力[0]=0xC0DE5EED であること。満たさなければ Reason 8 として送らない。

##### メモリ（すべて既存の ring 領域。新しい map は作らない）

S-1 までに使った 0x6000〜0x7FFF の空きでは足りないので、まだ使っていない 0x70014000 からの 8 KB を使う。

| IOVA | 大きさ | 内容 |
|---|---|---|
| 0x70014000 | 314 dw | IB5（下の表） |
| 0x70014800 | 32 dw（128 B） | VS（16命令） |
| 0x70014880 | 32 dw（128 B） | FS（16命令） |
| 0x70014900 | 8 dw | 頂点バッファ（2頂点 × vec4 float） |
| 0x70014C00 | 256 dw（1 KB） | 描画先。16×16 画素、RGBA8（FMT6_8_8_8_8_UNORM 0x30）、リニア、pitch 64 B。投入前に CPU が 0xFFFFFFFF で埋める |
| 0x70015000 | 16 dw | 番兵。投入前に 0xFFFFFFFF |
| 0x7001703C | 1 dw | data[15]。投入前に 0xFFFFFFFF、期待値 0xCAFE000D（IB の中の CCU flush） |
| 0x70017040 | 1 dw | data[16]。投入前に 0xFFFFFFFF、期待値 0xCAFE000E（ring の CACHE_FLUSH_TS） |

シェーダの先頭は 128 B 境界に置く（turnip の `tu6_emit_xs` の条件）。

##### 頂点バッファ（0x70014900）

| 頂点 | x | y | z | w |
|---|---|---|---|---|
| 0 | 4.0（0x40800000） | 4.0（0x40800000） | 0（0） | 1.0（0x3F800000） |
| 1 | 12.0（0x41400000） | 12.0（0x41400000） | 0（0） | 1.0（0x3F800000） |

RECTLIST の矩形は (4,4)〜(12,12) で、画素の中心が中に入るのは x=4..11、y=4..11 の **64 画素**になるはず [I]。turnip の r3d も、矩形の右下を「左上 + 幅」で渡している。

##### シェーダ（a6xx ir3。各命令は64ビットで、下位 dword が先）

VS（0x70014800）：

| # | 命令 | 下位 dword | 上位 dword |
|---|---|---|---|
| 0 | `nop` | 0x00000000 | 0x00000000 |
| 1 | `end` | 0x00000000 | 0x03000000 |
| 2〜15 | `nop` | 0 | 0 |

- 入力：VFD_DEST_CNTL_INSTR[0] が、頂点の4成分を r0.x〜r0.w に書く。
- 出力：SP_VS_OUT_REG[0] で、r0.xyzw（compmask 0xF）を位置として VPC の loc 0 に送る。
- レジスタ footprint は r0 だけ（FULLREGFOOTPRINT 1）。

FS（0x70014880）：

| # | 命令 | 下位 dword | 上位 dword |
|---|---|---|---|
| 0 | `mov.u32u32 r0.x, 0x3F800000`（R = 1.0） | 0x3F800000 | 0x204CC000 |
| 1 | `mov.u32u32 r0.y, 0x3E4CCCCD`（G = 0.2） | 0x3E4CCCCD | 0x204CC001 |
| 2 | `mov.u32u32 r0.z, 0`（B = 0） | 0x00000000 | 0x204CC002 |
| 3 | `mov.u32u32 r0.w, 0`（A = 0） | 0x00000000 | 0x204CC003 |
| 4 | `(rpt5)nop` | 0x00000000 | 0x00000500 |
| 5 | `end` | 0x00000000 | 0x03000000 |
| 6〜15 | `nop` | 0 | 0 |

- 出力：SP_FS_OUTPUT_REG[0] で、r0.xyzw を MRT0 の色とする（full precision）。
- 期待する画素は R=0xFF、G=0x33（0.2×255＝51.0000008）、B=0、A=0。G-5 と同じ並び（WZYX、R が最下位バイト）で、メモリ上は **0x000033FF**。並びが逆なら 0xFF330000 になる。R/G/B/A の値をすべて違えてあるので、どの成分がどこに出たかが分かる。
- 符号化は §9.21.31 と同じ規則。mov の DST は bit32..39＝レジスタ番号×4＋成分なので、r0.y〜r0.w は上位 dword の下位バイトが 1〜3 になる。

##### IB5（0x70014000、314 dw、103 packet）

packet の header は、これまでと同じ規則（pkt4 は count と register の奇数パリティ、pkt7 は count と opcode の奇数パリティ）で計算した。既知の 0x408E0701、0x488C0101、0x70BF8003、0x70460004、0x70268000、0x48088501 と照合済み。値の欄の 0x31 は CACHE_INVALIDATE（49）、0x1D は PC_CCU_FLUSH_COLOR_TS（29）。「位置」は IB 内の dword 番号（header の位置）。

グループの内訳：
- A（#1〜#27）：`tu6_init_hw` の CACHE_INVALIDATE と `tu6_init_static_regs`
- B（#28〜#41）：`tu_disable_draw_states` と `tu6_sysmem_render_begin`（window scissor、window offset、bin control、MSAA、marker）
- C（#42〜#55）：シェーダの段の有効化と、VS/FS のプログラム（`tu6_emit_xs_config` / `tu6_emit_xs`）
- D（#56〜#74）：VPC の linkage（位置だけ）、streamout なし、PC
- E（#75〜#79）：VFD（頂点 fetch 1本）
- F（#80〜#89）：FS の入力（なし）と出力（MRT0）
- G（#90〜#100）：GRAS の scissor、RB の MRT0、深度、ステンシル、LRZ を無効にする
- H（#101〜#103）：draw、CCU flush、WFI

| # | 位置 | packet | header | 値 | 意味 |
|---|---|---|---|---|---|
| 1 | 0 | pkt7 0x46 ×1 | 0x70460001 | 0x31 | CP_EVENT_WRITE CACHE_INVALIDATE |
| 2 | 2 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 3 | 3 | pkt4 0xAE00 ×1 | 0x40AE0001 | 6 | SP_DBG_ECO_CNTL |
| 4 | 5 | pkt4 0xAE03 ×2 | 0x40AE0302 | 0x1400、0 | SP_CHICKEN_BITS, SP_FLOAT_CNTL |
| 5 | 8 | pkt4 0xAE0F ×1 | 0x40AE0F01 | 0x3F | SP_PERFCTR_ENABLE |
| 6 | 10 | pkt4 0xB600 ×1 | 0x40B60001 | 0x5008000 | TPL1_DBG_ECO_CNTL |
| 7 | 12 | pkt4 0xB605 ×1 | 0x40B60501 | 0x44 | TPL1_UNKNOWN_B605 |
| 8 | 14 | pkt4 0xBE00 ×2 | 0x48BE0002 | 0x80、0 | HLSQ_UNKNOWN_BE00, BE01 |
| 9 | 17 | pkt4 0xBE04 ×1 | 0x40BE0401 | 0 | HLSQ_DBG_ECO_CNTL |
| 10 | 19 | pkt4 0x9600 ×1 | 0x48960001 | 0x2000000 | VPC_DBG_ECO_CNTL |
| 11 | 21 | pkt4 0x8600 ×1 | 0x40860001 | 0 | GRAS_DBG_ECO_CNTL |
| 12 | 23 | pkt4 0xAB20 ×1 | 0x48AB2001 | 0 | SP_IBO_COUNT |
| 13 | 25 | pkt4 0xB182 ×2 | 0x48B18202 | 0、0 | SP_UNKNOWN_B182, B183 |
| 14 | 28 | pkt4 0xA9A8 ×2 | 0x40A9A802 | 0、0 | SP_UNKNOWN_A9A8, SP_FS_PVT_MEM_HW_STACK_OFFSET |
| 15 | 31 | pkt4 0xAB00 ×1 | 0x40AB0001 | 5 | SP_MODE_CONTROL |
| 16 | 33 | pkt4 0xA007 ×3 | 0x40A00783 | 0、0、1 | VFD_MODE_CNTL, VFD_MULTIVIEW_CNTL, VFD_ADD_OFFSET |
| 17 | 37 | pkt4 0x9804 ×2 | 0x48980402 | 0x1F、1 | PC_MODE_CNTL, PC_POWER_CNTL |
| 18 | 40 | pkt4 0x8110 ×1 | 0x40811001 | 0 | GRAS_UNKNOWN_8110 |
| 19 | 42 | pkt4 0x8818 ×7 | 0x48881807 | 0、0、0、0、0、0、0 | RB_UNKNOWN_8818..881E |
| 20 | 50 | pkt4 0x88F0 ×1 | 0x4888F001 | 0 | RB_UNKNOWN_88F0 |
| 21 | 52 | pkt4 0x9236 ×1 | 0x40923601 | 0 | VPC_POINT_COORD_INVERT |
| 22 | 54 | pkt4 0x8099 ×1 | 0x40809901 | 0 | GRAS_SU_CONSERVATIVE_RAS_CNTL |
| 23 | 56 | pkt4 0x80AF ×1 | 0x4080AF01 | 0 | GRAS_UNKNOWN_80AF |
| 24 | 58 | pkt4 0x9602 ×1 | 0x40960201 | 0 | VPC_UNKNOWN_9602 |
| 25 | 60 | pkt4 0x9E72 ×1 | 0x409E7201 | 0 | PC_UNKNOWN_9E72 |
| 26 | 62 | pkt4 0xB309 ×1 | 0x40B30901 | 0xA2 | SP_TP_MODE_CNTL |
| 27 | 64 | pkt4 0x8864 ×2 | 0x40886402 | 0、0xFFFF0000 | RB_ALPHA_CONTROL, RB_BLEND_CNTL |
| 28 | 67 | pkt7 0x43 ×3 | 0x70438003 | 0x40000、0、0 | CP_SET_DRAW_STATE (DISABLE_ALL_GROUPS) |
| 29 | 71 | pkt4 0x80F0 ×2 | 0x4080F002 | 0、0xF000F | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 30 | 74 | pkt4 0x840A ×2 | 0x48840A02 | 0、0xF000F | GRAS_2D_RESOLVE_CNTL_1/2 |
| 31 | 77 | pkt4 0x8890 ×2 | 0x48889002 | 0、1 | RB_WINDOW_OFFSET, RB_SAMPLE_COUNT_CONTROL |
| 32 | 80 | pkt4 0x88D3 ×2 | 0x4088D302 | 0、0 | RB_BIN_CONTROL2, RB_WINDOW_OFFSET2 |
| 33 | 83 | pkt4 0xB4D1 ×1 | 0x48B4D101 | 0 | SP_WINDOW_OFFSET |
| 34 | 85 | pkt4 0xB307 ×1 | 0x48B30701 | 0 | SP_TP_WINDOW_OFFSET |
| 35 | 87 | pkt4 0x8800 ×4 | 0x48880004 | 0xC00000、0、0、4 | RB_BIN_CONTROL, RB_RENDER_CNTL, RB_RAS_MSAA_CNTL, RB_DEST_MSAA_CNTL |
| 36 | 92 | pkt4 0x80A0 ×4 | 0x4080A004 | 2、0xC00000、0、4 | GRAS_SC_CNTL, GRAS_BIN_CONTROL, GRAS_RAS_MSAA_CNTL, GRAS_DEST_MSAA_CNTL |
| 37 | 97 | pkt4 0xB300 ×2 | 0x40B30002 | 0、4 | SP_TP_RAS_MSAA_CNTL, SP_TP_DEST_MSAA_CNTL |
| 38 | 100 | pkt7 0x65 ×1 | 0x70E50001 | 1 | CP_SET_MARKER RM6_BYPASS |
| 39 | 102 | pkt7 0x1D ×1 | 0x709D0001 | 0 | CP_SKIP_IB2_ENABLE_GLOBAL |
| 40 | 104 | pkt7 0x64 ×1 | 0x70640001 | 1 | CP_SET_VISIBILITY_OVERRIDE |
| 41 | 106 | pkt7 0x63 ×1 | 0x70E30001 | 0 | CP_SET_MODE |
| 42 | 108 | pkt4 0xBB08 ×1 | 0x40BB0801 | 0xBF | HLSQ_INVALIDATE_CMD |
| 43 | 110 | pkt4 0xA823 ×3 | 0x48A82383 | 0x100、1、0 | SP_VS_CONFIG, SP_VS_INSTRLEN, SP_VS_PVT_MEM_HW_STACK_OFFSET |
| 44 | 114 | pkt4 0xA83B ×1 | 0x48A83B01 | 0 | SP_HS_CONFIG |
| 45 | 116 | pkt4 0xA863 ×1 | 0x40A86301 | 0 | SP_DS_CONFIG |
| 46 | 118 | pkt4 0xA894 ×1 | 0x48A89401 | 0 | SP_GS_CONFIG |
| 47 | 120 | pkt4 0xAB04 ×2 | 0x48AB0402 | 0x100、1 | SP_FS_CONFIG, SP_FS_INSTRLEN |
| 48 | 123 | pkt4 0xB800 ×4 | 0x48B80004 | 0x101、0、0、0 | HLSQ_VS_CNTL, HS, DS, GS |
| 49 | 128 | pkt4 0xBB10 ×2 | 0x40BB1002 | 0x101、0 | HLSQ_FS_CNTL, HLSQ_SHARED_CONSTS |
| 50 | 131 | pkt4 0xA800 ×1 | 0x40A80001 | 0x100080 | SP_VS_CTRL_REG0 |
| 51 | 133 | pkt4 0xA81B ×7 | 0x40A81B07 | 0、0x70014800、0、0、0、0、0 | SP_VS_OBJ_FIRST_EXEC_OFFSET, OBJ_START lo/hi, PVT_MEM_PARAM, PVT_MEM_ADDR lo/hi, PVT_MEM_SIZE |
| 52 | 141 | pkt7 0x32 ×3 | 0x70328003 | 0x620000、0x70014800、0 | CP_LOAD_STATE6_GEOM (SB6_VS_SHADER, 1 unit) |
| 53 | 145 | pkt4 0xA980 ×1 | 0x40A98001 | 0x81000080 | SP_FS_CTRL_REG0 |
| 54 | 147 | pkt4 0xA982 ×7 | 0x48A98207 | 0、0x70014880、0、0、0、0、0 | SP_FS_OBJ_FIRST_EXEC_OFFSET .. PVT_MEM_SIZE |
| 55 | 155 | pkt7 0x34 ×3 | 0x70348003 | 0x720000、0x70014880、0 | CP_LOAD_STATE6_FRAG (SB6_FS_SHADER, 1 unit) |
| 56 | 159 | pkt4 0x9B00 ×2 | 0x409B0002 | 0、4 | PC_PRIMITIVE_CNTL_0, PC_VS_OUT_CNTL |
| 57 | 162 | pkt4 0xA802 ×2 | 0x48A80202 | 1、0xF00 | SP_VS_PRIMITIVE_CNTL, SP_VS_OUT_REG[0] |
| 58 | 165 | pkt4 0xA813 ×1 | 0x48A81301 | 0 | SP_VS_VPC_DST_REG[0] |
| 59 | 167 | pkt4 0x9300 ×2 | 0x48930002 | 0、0xFF0004 | VPC_UNKNOWN_9300, VPC_VS_PACK |
| 60 | 170 | pkt4 0x9101 ×1 | 0x48910101 | 0xFFFF00 | VPC_VS_CLIP_CNTL |
| 61 | 172 | pkt4 0x9311 ×1 | 0x48931101 | 0xFFFF00 | VPC_VS_CLIP_CNTL_V2 |
| 62 | 174 | pkt4 0x8000 ×2 | 0x40800002 | 0x381、0 | GRAS_CL_CNTL, GRAS_VS_CL_CNTL |
| 63 | 177 | pkt4 0x9104 ×1 | 0x48910401 | 0xFFFF | VPC_VS_LAYER_CNTL |
| 64 | 179 | pkt4 0x9314 ×1 | 0x48931401 | 0xFFFF | VPC_VS_LAYER_CNTL_V2 |
| 65 | 181 | pkt4 0x809B ×1 | 0x48809B01 | 0 | GRAS_VS_LAYER_CNTL |
| 66 | 183 | pkt4 0x9107 ×1 | 0x48910701 | 0 | VPC_UNKNOWN_9107 |
| 67 | 185 | pkt4 0x9200 ×1 | 0x40920001 | 0 | VPC_VARYING_INTERP_MODE[0] |
| 68 | 187 | pkt4 0x9208 ×1 | 0x48920801 | 0 | VPC_VARYING_PS_REPL_MODE[0] |
| 69 | 189 | pkt4 0x9210 ×7 | 0x48921007 | 0、0、0xFFFFFFFF、0xFFFFFFFF、0xFFFFFFFF、0xFFFFFFFF、0 | VPC_UNKNOWN_9210/9211, VPC_VAR_DISABLE[0..3], VPC_SO_CNTL |
| 70 | 197 | pkt4 0x9304 ×3 | 0x40930483 | 0xFF00FF00、0、1 | VPC_CNTL_0, VPC_SO_STREAM_CNTL, VPC_SO_DISABLE |
| 71 | 201 | pkt4 0x9806 ×1 | 0x40980601 | 0 | PC_PS_CNTL |
| 72 | 203 | pkt4 0x9808 ×1 | 0x48980801 | 0 | PC_SO_STREAM_CNTL |
| 73 | 205 | pkt4 0x9980 ×1 | 0x40998001 | 0 | PC_RASTER_CNTL |
| 74 | 207 | pkt4 0x9B07 ×1 | 0x489B0701 | 0 | PC_MULTIVIEW_CNTL |
| 75 | 209 | pkt4 0xA000 ×7 | 0x48A00007 | 0x101、0xFCFCFCFC、0xFCFC、0xFCFCFCFC、0xFC、0xFCFC、0 | VFD_CONTROL_0..6 |
| 76 | 217 | pkt4 0xA00E ×2 | 0x40A00E02 | 0、0 | VFD_INDEX_OFFSET, VFD_INSTANCE_START_OFFSET |
| 77 | 220 | pkt4 0xA010 ×4 | 0x40A01004 | 0x70014900、0、0x20、0x10 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 78 | 225 | pkt4 0xA090 ×2 | 0x48A09002 | 0xC8200000、1 | VFD_DECODE[0] INSTR, STEP_RATE |
| 79 | 228 | pkt4 0xA0D0 ×1 | 0x40A0D001 | 0xF | VFD_DEST_CNTL_INSTR[0] |
| 80 | 230 | pkt4 0xA99E ×1 | 0x40A99E01 | 8 | SP_FS_PREFETCH_CNTL |
| 81 | 232 | pkt4 0xB980 ×1 | 0x48B98001 | 0 | HLSQ_FS_CNTL_0 |
| 82 | 234 | pkt4 0xB982 ×5 | 0x40B98285 | 7、0xFCFCFCFC、0xFCFCFCFC、0xFCFCFCFC、0xFCFC | HLSQ_CONTROL_1..5_REG |
| 83 | 240 | pkt4 0x8005 ×1 | 0x40800501 | 0 | GRAS_CNTL |
| 84 | 242 | pkt4 0x8809 ×7 | 0x48880907 | 0、0、0、1、0xF、0、0 | RB_RENDER_CONTROL0/1, RB_FS_OUTPUT_CNTL0/1, RB_RENDER_COMPONENTS, RB_DITHER_CNTL, RB_SRGB_CNTL |
| 85 | 250 | pkt4 0x8810 ×2 | 0x40881002 | 0、0x10 | RB_SAMPLE_CNTL, RB_UNKNOWN_8811 |
| 86 | 253 | pkt4 0x8100 ×2 | 0x48810002 | 0、0 | GRAS_LRZ_CNTL, GRAS_LRZ_PS_INPUT_CNTL |
| 87 | 256 | pkt4 0x8109 ×1 | 0x48810901 | 0 | GRAS_SAMPLE_CNTL |
| 88 | 258 | pkt4 0xA989 ×6 | 0x40A98986 | 0、0、0xF、0xFCFCFC00、1、0 | SP_BLEND_CNTL, SP_SRGB_CNTL, SP_FS_RENDER_COMPONENTS, SP_FS_OUTPUT_CNTL0/1, SP_FS_OUTPUT_REG[0] |
| 89 | 265 | pkt4 0xA996 ×1 | 0x48A99601 | 0x30 | SP_FS_MRT_REG[0] |
| 90 | 267 | pkt4 0x8090 ×1 | 0x40809001 | 0 | GRAS_SU_CNTL |
| 91 | 269 | pkt4 0x80D0 ×2 | 0x4880D002 | 0、0x7FFF7FFF | GRAS_SC_VIEWPORT_SCISSOR_TL/BR[0] |
| 92 | 272 | pkt4 0x80B0 ×2 | 0x4880B002 | 0、0x7FFF7FFF | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 93 | 275 | pkt4 0x8094 ×1 | 0x48809401 | 0 | GRAS_SU_DEPTH_PLANE_CNTL |
| 94 | 277 | pkt4 0x8098 ×1 | 0x48809801 | 0 | GRAS_SU_DEPTH_BUFFER_INFO |
| 95 | 279 | pkt4 0x8114 ×2 | 0x48811402 | 0、0 | GRAS_SU_DEPTH_CNTL, GRAS_SU_STENCIL_CNTL |
| 96 | 282 | pkt4 0x8820 ×8 | 0x40882008 | 0x780、0、0x30、1、0、0x70014C00、0、0 | RB_MRT[0] CONTROL, BLEND_CONTROL, BUF_INFO, PITCH, ARRAY_PITCH, BASE lo/hi, BASE_GMEM |
| 97 | 291 | pkt4 0x8870 ×3 | 0x40887083 | 0、0、0 | RB_DEPTH_PLANE_CNTL, RB_DEPTH_CNTL, RB_DEPTH_BUFFER_INFO |
| 98 | 295 | pkt4 0x8880 ×2 | 0x40888002 | 0、0 | RB_STENCIL_CONTROL, RB_STENCIL_INFO |
| 99 | 298 | pkt4 0x8887 ×3 | 0x48888783 | 0、0、0 | RB_STENCILREF, RB_STENCILMASK, RB_STENCILWRMASK |
| 100 | 302 | pkt4 0x8898 ×1 | 0x40889801 | 0 | RB_LRZ_CNTL |
| 101 | 304 | pkt7 0x38 ×3 | 0x70388003 | 0x88、1、2 | CP_DRAW_INDX_OFFSET (RECTLIST, AUTO_INDEX, 1 instance, 2 vertices) |
| 102 | 308 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x7001703C、0、0xCAFE000D | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[15] |
| 103 | 313 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |

値の根拠（turnip と違えたところ、注意するところ）：
- **static の値（A）**：a635 の `magic_regs`（`freedreno_devices.py`）を使う。SP_DBG_ECO_CNTL=0x6、SP_CHICKEN_BITS=0x1400、TPL1_DBG_ECO_CNTL=0x05008000、VPC_DBG_ECO_CNTL=0x02000000、GRAS / HLSQ_DBG_ECO_CNTL=0、PC_MODE_CNTL=0x1F、PC_POWER_CNTL=1。PC_POWER_CNTL は turnip の `tu6_init_static_regs` には無いが、magic_regs の一つなので入れる。SP_TP_MODE_CNTL は 0xA0｜ISAMMODE_GL(2) = 0xA2。border color（SP_TP_BORDER_COLOR_BASE_ADDR）は texture を使わないので書かない。
- **SP_VS_CTRL_REG0 = 0x00100080：** FULLREGFOOTPRINT 1（bit7..12）、MERGEDREGS（VS では bit20）。HALFREGFOOTPRINT は 0。
- **SP_FS_CTRL_REG0 = 0x81000080：** FULLREGFOOTPRINT 1、UNK24（turnip が常に立てる）、MERGEDREGS（FS では bit31）。THREADSIZE は THREAD64（0）、VARYING は 0。HLSQ_FS_CNTL_0 も THREAD64 で varying なし（0）。
- **HLSQ_VS_CNTL / HLSQ_FS_CNTL = 0x101：** CONSTLEN 4 vec4（shr 2 で 1）、ENABLED。S-1 の HLSQ_CS_CNTL と同じ形。
- **SP_xS_CONFIG = 0x100：** ENABLED だけ。HS/DS/GS は SP_xS_CONFIG と HLSQ_xS_CNTL を 0 にして無効。
- **CP_LOAD_STATE6：** VS は CP_LOAD_STATE6_GEOM（0x32）で SB6_VS_SHADER（8）、FS は CP_LOAD_STATE6_FRAG（0x34）で SB6_FS_SHADER（0xC）。どちらも ST6_SHADER、SS6_INDIRECT、NUM_UNIT 1（instrlen 1）。dword0 は 0x00620000 / 0x00720000（S-1 の CS は 0x00760000）。
- **VPC：** FS が varying を読まないので、linkage は位置だけ（loc 0、4成分）。SP_VS_OUT_REG[0]=0x0F00（r0、compmask 0xF）、SP_VS_VPC_DST_REG[0]=0、VPC_VS_PACK=0x00FF0004（STRIDE_IN_VPC 4、POSITIONLOC 0、PSIZELOC 0xFF）、PC_VS_OUT_CNTL=4、SP_VS_PRIMITIVE_CNTL=1（出力1個）。clip と layer の loc は 0xFF。VPC_CNTL_0=0xFF00FF00（varying なし、PRIMIDLOC / VIEWIDLOC 0xFF）、VPC_VAR_DISABLE はすべて 1。
- **streamout なし：** `tu6_setup_streamout` は CP_CONTEXT_REG_BUNCH で VPC_SO_CNTL、VPC_SO_STREAM_CNTL、PC_SO_STREAM_CNTL（gen4 は tess_use_shared）に 0 を書く。ここでは同じ値を pkt4 で書く。VPC_SO_DISABLE=1 は static の値。
- **VFD：** VFD_CONTROL_0=0x101（FETCH_CNT 1、DECODE_CNT 1）。VFD_CONTROL_1〜5 の sysval はすべて r63.x（0xFC）、VFD_CONTROL_6=0。VFD_FETCH[0]：BASE 0x70014900、SIZE 32 B、STRIDE 16 B。VFD_DECODE[0].INSTR=0xC8200000（IDX 0、OFFSET 0、FORMAT FMT6_32_32_32_32_FLOAT 0x82、SWAP WZYX、UNK30、FLOAT）、STEP_RATE 1（turnip の頂点単位の divisor）。VFD_DEST_CNTL_INSTR[0]=0xF（WRITEMASK 0xF、REGID r0.x）。
- **FS の入力：** SP_FS_PREFETCH_CNTL=0x8（prefetch 0 個、IJ_WRITE_DISABLE）。HLSQ_CONTROL_1=7（PRIMALLOCTHRESHOLD、a6xx_base の値）、HLSQ_CONTROL_2〜4=0xFCFCFCFC、HLSQ_CONTROL_5=0xFCFC。GRAS_CNTL、RB_RENDER_CONTROL0/1、RB_SAMPLE_CNTL、GRAS_LRZ_PS_INPUT_CNTL、GRAS_SAMPLE_CNTL は 0。
- **FS の出力：** SP_FS_OUTPUT_CNTL0=0xFCFCFC00（深度、sample mask、stencil ref は出さない）、SP_FS_OUTPUT_CNTL1=1（MRT 1個）、SP_FS_OUTPUT_REG[0]=0（r0.x、full）、SP_FS_RENDER_COMPONENTS=0xF。RB 側は RB_FS_OUTPUT_CNTL0=0、RB_FS_OUTPUT_CNTL1=1、RB_RENDER_COMPONENTS=0xF。SP_FS_MRT_REG[0]=0x30（UNORM なので SINT / UINT は 0）。
- **MRT0：** RB_MRT[0].CONTROL=0x780（COMPONENT_ENABLE 0xF、ブレンドと ROP なし）、BLEND_CONTROL=0、BUF_INFO=0x30（リニア、WZYX）、PITCH=1（64 B、shr 6）、ARRAY_PITCH=0、BASE=0x70014C00、BASE_GMEM=0。RB_RENDER_CNTL=0（UBWC の flag なし）。RB_BLEND_CNTL=0xFFFF0000（SAMPLE_MASK 0xFFFF）、SP_BLEND_CNTL=0。
- **GRAS：** GRAS_CL_CNTL=0x381（CLIP_DISABLE、VP_CLIP_CODE_IGNORE、VP_XFORM_DISABLE、PERSP_DIVISION_DISABLE）、GRAS_SU_CNTL=0（cull なし）、GRAS_SC_CNTL=2（CCUSINGLECACHELINESIZE 2）。viewport と screen の scissor は (0,0)〜(0x7FFF,0x7FFF)。window scissor と GRAS_2D_RESOLVE_CNTL は (0,0)〜(15,15)（端を含む）。
- **sysmem：** GRAS_BIN_CONTROL と RB_BIN_CONTROL は 0x00C00000（BUFFERS_LOCATION = BUFFERS_IN_SYSMEM、RENDER_MODE = RENDERING_PASS、bin の大きさ 0）。LRZ feedback は 0 にした（LRZ 自体を使わない）。RB_BIN_CONTROL2=0。window offset（RB / RB2 / SP / SP_TP）はすべて 0。MSAA は1サンプルで MSAA_DISABLE（RAS 側 0、DEST 側 4）。
- **marker：** CP_SET_MARKER は RM6_BYPASS（1、新しい名前は RM6_DIRECT_RENDER）。S-1 で RM6_COMPUTE にしたので、描画の前に戻す。CP_SKIP_IB2_ENABLE_GLOBAL 0、CP_SET_VISIBILITY_OVERRIDE 1、CP_SET_MODE 0 は `tu6_sysmem_render_begin` と同じ。CP_SET_DRAW_STATE は DISABLE_ALL_GROUPS（bit18）だけ。
- **draw：** CP_DRAW_INDX_OFFSET の dword0 = 0x88（PRIM_TYPE DI_PT_RECTLIST 8、SOURCE_SELECT DI_SRC_SEL_AUTO_INDEX 2<<6、VIS_CULL IGNORE_VISIBILITY 0）、instance 数 1、頂点数 2（`r3d_run` と同じ）。
- **後始末：** RB は CCU を通して書くので、PC_CCU_FLUSH_COLOR_TS で data[15] に 0xCAFE000D を書かせる（G-5 と同じ形）。そのあと WFI。

##### ring（WPTR 82 → 91）

```
CP_INDIRECT_BUFFER（0x70BF8003）, 0x70014000, 0, 314
CP_EVENT_WRITE（0x70460004）, 4 (CACHE_FLUSH_TS), 0x70017040, 0, 0xCAFE000E
```

##### 投入前の CPU 処理

1. IB5、VS、FS、頂点バッファを書く。描画先 256 dw、番兵 16 dw、data[15]、data[16] を 0xFFFFFFFF にする。
2. barrier を置いてから IB5・シェーダ・頂点バッファを読み返して比べ、記録する。違えば投入しない。
3. S-1 と同じく前段の状態を確かめる：ring[0..81]、既存の IB、data[0..14]、S-1 の出力、WPTR・RPTR・shadow がすべて 82、MASK=0。

##### 待ちと判定

fence（0xCAFE000E）と idle の待ちは、G-5 / S-1 と同じ関数と時間上限を使う（WPTR 91、エラー bit も同じ）。

Checks の各 bit：
- 1：S-1 が成功している
- 2：CP が idle で、WPTR・RPTR・shadow が 91、エラーの割り込みがなく、RBBM が busy でない
- 4：data[15] が 0xCAFE000D で、data[16] が 0xCAFE000E
- 8：四角形の中の 64 画素（x=4..11、y=4..11）がすべて 0x000033FF
- 16：四角形の外の 192 画素と番兵 16 dw がすべて 0xFFFFFFFF のまま

期待値は 0x1F。

##### 記録（EpiDiag `GpuGmuR1`、REG_BINARY）

- 前段の要約：S-1 の Checks と Reason
- 追加 ring packet（9 dw）、VS（32 dw）、FS（32 dw）、頂点バッファ（8 dw）の読み返し
- IB5 の読み返しの結果：不一致の数、最初の不一致の位置と値（IB5 全体は大きいので、全部は残さなくてよい）
- 描画先 256 dw の投入後の値（全部）と、番兵 16 dw の投入後の値
- 集計：0x000033FF の画素数（中／外）、0xFFFFFFFF の画素数、それ以外の画素数と最初のその位置と値
- data[15] / data[16] の投入前後の値
- S-1 と同じ CP / RBBM の診断値：CpHwFault、CpInterrupt、CpProtect、CpStatus1、IbBase と Remaining、RBBM_STATUS、INT_STATUS、CX busy
- global fault と context bank の fault（FSR / FAR / FSYNR）
- ring 領域の走査：0x000033FF と 0xFF330000 の個数と最初の位置。除外する範囲は、S-1 の除外に加えて `[0x4000,0x44E8)`（IB5）、`[0x4800,0x4920)`（シェーダと頂点）、`[0x4C00,0x5040)`（描画先と番兵）。data の範囲は `[0x7000,0x7044)` に広げる。

breadcrumb は 0x1800 番台とする。S-1 と同じく、各段階の直前に guard を置く。

##### 結果の読み方

| 観測 | 判断 |
|---|---|
| Checks 0x1F | VS/FS による初めての 3D 描画が成功した。次は描画先を scanout のフレームバッファにする、または varying を使う（色を頂点ごとに変える）方向に進む |
| CpProtect が 0 でない | IB のどこかが保護されたレジスタに触れた。CP_PROTECT_STATUS の番地から packet を特定する（机上では 190 個とも範囲外のはず） |
| CP が DRAW で止まる（RPTR が 91 に届かず、IbRemaining が残る、または idle にならない） | 3D の状態が足りない。RBBM_STATUS の busy bit（VFD、PC、VPC、RAS、RB、SP など）から止まったブロックを絞る。最初に疑うのは VFD の fetch、VPC の linkage、HLSQ の FS の設定 |
| idle になり data[15] も書かれたが、画素が全部 0xFFFFFFFF | 描画が捨てられた。候補は rasterization（scissor、CL_CNTL、RECTLIST の座標の解釈）、FS の出力（RENDER_COMPONENTS、MRT の COMPONENT_ENABLE）、VS の位置（VFD が r0 に書いていない） |
| 256 画素がすべて塗られた | scissor か座標の解釈が違う（矩形が全体を覆った） |
| 64 画素が塗られたが値が違う | 0xFF330000 ならバイトの並びが逆。そのほかの値なら、FS の出力レジスタか MRT の形式の解釈を見直す |
| 塗られた画素の数が 64 と違う（49、81 など） | 画素の中心と矩形の端の扱いの違い。描画は成功している |
| 走査で別の場所に見つかる | RB_MRT_BASE か PITCH の解釈の誤り |
| context bank の fault | FAR が 0x70014900 付近なら VFD の読み込み、0x70014C00 付近なら RB の書き込み、0x700148xx なら命令の読み込みの経路 |

#### 9.21.35 R-1 の実装（v72 で実行、§9.21.36）

- `EpiGpuProbe2` の bit0（`EPI_GMU_PROBE2_R1=1`）を追加した。旧値がちょうど `0xBFFFFE80` で新値が1の組み合わせだけを許容し、新値の未知ビットや前提不足は GPU に触る前に status=6。両値を先に読み、ワンショット解除は両方を0にして同じキーを flush する。解除・flush の失敗は status=7。Probe2=0 / 未設定の場合の試験内容と既存の依存関係は変更しない。
- S-1 の後、OOB を解除する前に実行する。S-1 の Cp.Status 成功、Reason=0、Checks=`0x1F`、WPTR=82、data[14]=`0xCAFE000C`、出力[0]=`0xC0DE5EED` を要求し、不成立なら R-1 の Cp.Reason=8 で未投入とする。入口でも RPTR / WPTR / shadow=82、ring[0..81]、既存の IB と compute シェーダ、data[0..14]、S-1 の全出力、MASK=0 を確認する。前提不成立では新しいバッファを変更しない。
- IB5 の314 dwordは §9.21.34 の103 packet表から転記し、指定された `r1_ib5.txt` と全語が一致することを確認した。ビルドは Temp のファイルやスクリプトには依存しない。VS / FS / 頂点は仕様の固定値。IB・シェーダ・頂点・描画先はすべて既存の ring メモリに置き、SMMU や GPU メモリ確保を追加しない。
- 描画先256語、番兵16語、data[15..16] を `0xFFFFFFFF` で準備し、IB・VS・FS・頂点・追加 ring を書いてメモリバリアを置く。読み返しを比べ、IB は不一致数・最初の位置と値、他は全値を記録する。不一致なら投入しない。ring[82..90] に IB 呼び出しと CACHE_FLUSH_TS、WPTR=91。待ちとエラー割り込みの扱いは S-1 と同じ。
- 描画先と番兵は全値を記録する。`0x000033FF` の矩形内／外の個数、全体の `0xFFFFFFFF` の数、それら以外の値の数・最初の画素番号と値を集計する。判定は仕様の5条件で、全成功=`0x1F`。49画素や81画素、チャンネルの並びが違う場合を成功に丸めず、そのまま判定と値を残す。
- ring 走査は `0x000033FF` / `0xFF330000` の個数と最初のバイト位置を別々に記録する。除外はバイトの半開区間 `[0,0x16C)`、`[0x4000,0x44E8)`、`[0x4800,0x4920)`、`[0x4C00,0x5040)`、`[0x6000,0x6240)`、`[0x6300,0x6400)`、`[0x6800,0x6880)`、`[0x7000,0x7044)`、`[0x7400,0x7840)`、`[0x7C00,0x7C40)`。対象は6898 dword。
- global / context bank の fault、CP / RBBM / CX の状態は既存と同じ読み取りで残す。GX の前提が崩れた後は GX の診断読みを中止し、CPU メモリの記録は続ける。最初の Reason を保持する。OOB 解除、slumber、reset、idle 確認、復元は変更しない。安全に片付いた R-1 の失敗は GMU status=15、片付け失敗は8 / KeepCx。KeepCx 時は描画先・IB・シェーダも既存 ring とともに保持する。

`GpuGmuR1` は REG_BINARY、**1716バイト（ULONG 429個）**。既存の診断形式は変更しない。

```text
{ Cp (140-byte GpuGmuG2 layout), SChecks, SReason, Packet[9], Vs[32], Fs[32], Vertices[8],
  IbBadCount, IbFirstBad, IbBadValue, Target[256], Sentinel[16],
  InsideMatches, OutsideMatches, WhiteCount, OtherCount, OtherFirst, OtherValue,
  DataBefore[2], DataAfter[2], CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining,
  GlobalStatus[2], GlobalBefore[4], GlobalAfter[4], MaskBefore, MaskAtSubmit, MaskAfter,
  ScanCount[2], ScanFirst[2], ScanDwords, Checks, Prepared }
```

- SChecks / SReason は S-1 の要約。Checks の bit0 は S-1 成功、bit1 は idle・91・エラーなし、bit2 は2個の fence 値、bit3 は矩形内64画素、bit4 は矩形外192画素と番兵16個。前段が通った時点で bit0 を立てる。DataBefore / After の順は data[15] / [16]。
- IbFirstBad は IB 内 dword番号、OtherFirst は行優先の画素番号（y×16+x）、ScanFirst は ring 内バイト位置。最初の該当値なし／未記録は `0xFFFFFFFF`。IbBadCount と画素の集計は準備・読み返しを行った後だけ有効。Prepared / Checks は0から始める。Cp の SQE 前後と Packet は未使用、SqeWritten=0。Global の順は sGFSR / sGFSYNR0 / 1 / 2、読み取りの NTSTATUS は GlobalStatus に保存する。

| breadcrumb | 内容 |
|---|---|
| 0x1800 / 0x1801 | 既存2ページの map / 前段の状態と MASK |
| 0x1802 | 元の global fault |
| 0x1803 | IB・VS・FS・頂点・描画先・番兵・ring の準備と読み返し |
| 0x1804 | MASK 再確認、WPTR=91 |
| 0x1805 / 0x1806 | fence / idle 待ち |
| 0x1810〜0x181B | RPTR、WPTR、HW_FAULT、CP_INT、PROTECT、STATUS_1、RBBM、INT0、IB1_BASE下位／上位、IB1_REM_SIZE、MASK |
| 0x1820 | 後の global fault |

shim と試験ケースには、Probe2 の厳密な組み合わせ、64画素の模擬描画、49／81画素やチャンネル反転、外側／番兵破壊、IB・VS・FS・頂点の読み返し破壊で未投入となること、走査の境界と2色、再送と時間切れ、エラー割り込み、breadcrumb / map / GX / 前段 / MASK の失敗、最初の Reason、旧モードで未実行、KeepCx 時の保持を追加した。ホスト peer は shader ISA や rasterizer の正しさを検証するものではない。テスト、ビルド、版番号変更、配置、実機実行、コミットは行っていない。

#### 9.21.36 v72 の結果（R-1、2026-11-13）：最初の 3D 描画

v72（20.0.2.72、oem130）。ビルド修正はなかった。机上試験（SMMU / GMU）は通った。phone を 22:02 に再起動したあと、EpiGpuProbe=0xBFFFFE80、EpiGpuProbe2=1 で実行した。**GpuGmuStatus 0、NtStatus 0**。KeepCx 0、DisableStatus 0、FaultStatus 0、Step 0xFFFF で、両 probe は0に戻った。phone は落ちていない。

**GpuGmuR1（1716 B）：**
- Cp：Attempted 1、Reason 0、Status 0、WptrWrites 1（再送なし）。WPTR は 0x52 → 0x5B（82 → 91）、RPTR と shadow も 91。RBBM_STATUS 1、INT_STATUS 0、CP_HW_FAULT 0。
- SChecks 0x1F、SReason 0（同じ実行の S-1 も WPTR 73 → 82 で成功）。
- Packet の読み返しは書いた値と一致した。IbBadCount 0、VS / FS / 頂点も一致した。
- **描画先：x,y = 4..11 の 64 画素がすべて 0x000033FF、残り 192 画素は 0xFFFFFFFF**。InsideMatches 64、OutsideMatches 0、WhiteCount 192、OtherCount 0。番兵16語は変化なし。
- data[15] = 0xCAFE000D（PC_CCU_FLUSH_COLOR_TS）、data[16] = 0xCAFE000E（CACHE_FLUSH_TS）。
- CP_INTERRUPT、CP_PROTECT、CP_STATUS_1 は 0。IB1_BASE は 0x70014000、IB1_REM_SIZE は 0。
- global fault は前後とも 0、MASK は 0 / 0 / 0。
- 走査では 6898 dw の中に 0x000033FF も 0xFF330000 も 0 個だった。
- context bank の FSR 0x400、FAR 0x0001F734_6FE73FD7、FSYNR 0x000F001B は、同じ実行の S-1 の記録と同じ値であり、R-1 で新しく起きた fault ではない。
- **Checks 0x1F**、Prepared 1。

**結論：** VS / FS のグラフィックスパイプライン（VFD → VS → VPC → GRAS → RB → CCU → sysmem）で、RECTLIST の四角形を1枚描けた。これは Epinephrine で初めての 3D 描画である。次のことが確かめられた。
- `nop` / `end` だけの VS でも、VFD が置いた位置がそのまま出力として使われる。
- §9.21.34 の 190 レジスタの組で足りていた。
- RGBA8 の成分順は R が最下位バイトである（0xFF330000 ではなく 0x000033FF）。
- RECTLIST の端の規則では (4,4)–(12,12) が 8×8 = 64 画素になる。

#### 9.21.37 D-1 の提案：画面の framebuffer に四角形を描く（文章仕様、未実装）

R-1 の描画を、DPU が実際に表示している framebuffer に向ける。GPU の描いた画素が初めて画面に出る段階。この段階で決めるのは、framebuffer の場所・形式、pitch の制約の回避、画面を元に戻す手順、試験の判定方法である。

**framebuffer の事実：**
- Silicium の SimpleFbDxe は、base を MemoryMap の "Display Reserved"（0xE1000000、0x2400000）に置く。`PixelsPerScanLine = Width`、形式は `PixelBlueGreenRedReserved8BitPerColor` である。spacewarPkg の PCD は 1080 × 2400 × 32 bpp。
- したがって pitch は **4320 B**（1080 × 4）、1 画素はメモリ順に B, G, R, X になる。
- Epinephrine の DOD は `DxgkCbAcquirePostDisplayOwnership` で同じ buffer を受け取り、CPU でコピーしている。表示が更新されるので、DPU はこの buffer を読み続けている（パネルは DSI コマンドモードで、UEFI が autorefresh を有効にしている前提）。
- GPU の probe（bdd.cxx:90）は `AcquirePostDisplayOwnership`（bdd.cxx:105）より前に走る。そのため probe の時点では DispInfo がない。

**pitch の制約：** RB_MRT[n].PITCH と RB_A2D_DEST_BUFFER_PITCH はどちらも `shr="6"` で、BASE は `align="64"` である。4320 は 64 の倍数でない（67.5）ため、framebuffer をそのまま描画先にはできない。

**回避策：** 2 行分の 8640 B（= 135 × 64）を pitch として、2 回描く。
- パス A（偶数行）：base は行 Y0 の先頭。Y0 を偶数にすると 64 B に揃う。
- パス B（奇数行）：行 Y0+1 の先頭は 32 B ずれる。そこで base をその 32 B 手前（= 8 画素手前）にし、x を +8 して描く。
- どちらのパスも、view の行 v が実際の行 Y0+2v（A）または Y0+1+2v（B）に対応する。
- window・screen の scissor を四角形にちょうど合わせる。こうすれば、端の規則がずれても四角形の外には書かれない。

**D-0（前提、GPU に触らない）：** StartDevice の `AcquirePostDisplayOwnership` 成功後に、DispInfo を EpiDiag に記録する。
- 値は DWORD の `DispPhysLow / DispPhysHigh / DispWidth / DispHeight / DispPitch / DispFormat` とする。
- EpiDiag は volatile なので、同じ boot 内の次の restart-device まで残る。
- D-1 はこれを読んで、次の値と完全に一致するときだけ実行する：PhysLow `0xE1000000`、High 0、1080、2400、4320、Format 21（A8R8G8B8）または 22（X8R8G8B8）。
- 一致しない、または値がない場合は、GPU に触る前に止める。つまり D-1 は「reboot 後に一度 driver が普通に start した状態」から、restart-device で実行する。

**probe：** `EpiGpuProbe2` の bit1 を D-1 とする。D-1 は bit0（R-1）を必要とし、実行値は Probe 0xBFFFFE80 + Probe2 **3** である。許す組み合わせは Probe2 ∈ {0, 1, 3} だけ（1 と 3 は Probe 0xBFFFFE80 のときだけ）。それ以外は status 6。ワンショット解除は R-1 と同じ。

**配置：**

| 項目 | 場所 | 内容 |
|---|---|---|
| framebuffer band | PA 0xE1462000–0xE1582000（0x120000 B、288 page）→ IOVA **0x71000000** | 行 1064..1335 を含む page 範囲。D-1 を要求したときだけ、region 作成時（SMMU enable 前）に map する。Flags は ring と同じ READ|WRITE。**確保・ゼロ埋め・解放をしない外部メモリ**として扱う。 |
| IB6 | 0x70014500（72 dw、19 packet） | 下表 |
| FS2 | 0x70014A00（32 dw） | `mov r0.x=0.0, r0.y=0.2, r0.z=1.0, r0.w=1.0`、`(rpt5)nop`、`end`。dword：`00000000 204CC000 3E4CCCCD 204CC001 3F800000 204CC002 3F800000 204CC003 00000000 00000500 00000000 03000000`、残り 0 |
| 頂点 A | 0x70014A80 | (412,0,0,1)、(668,128,0,1)：`43CE0000 0 0 3F800000 44270000 43000000 0 3F800000` |
| 頂点 B | 0x70014AA0 | (420,0,0,1)、(676,128,0,1)：`43D20000 0 0 3F800000 44290000 43000000 0 3F800000` |
| data[17..19] | 0x70017044 / 48 / 4C | 0xCAFE000F / 0xCAFE0010 / 0xCAFE0011 |

- 四角形は列 412..667、行 1072..1327（256 × 256、画面中央）。
- 行 r・列 x の IOVA は `0x71000000 + r×4320 + 4x − 0x462000`。
- パス A の base は 0x71008A00（行 1072）。パス B の base は 0x71009AC0（行 1073 の 0x71009AE0 の 32 B 手前）。どちらも 64 B に揃い、RB_MRT PITCH の値は 135 である。
- 期待画素は **0xFFFF3300**（B 0、G 0x33、R 0xFF、X 0xFF）。R-1 で確かめた成分順（x が最下位バイト）をそのまま使う。alpha を 1.0 にするのは、DPU の SSPP 形式が alpha を使う場合に透明にならないようにするため。R-1 の色 0x000033FF とも区別できる。

**IB6：** R-1 の IB5 が設定した状態はそのまま残る。同じ OOB 内で続けて実行し、CP は reset しない。IB6 は FS の差し替えと、パスごとの差分だけを書く。22 個の pkt4 register はすべて CP_PROTECT の範囲外（prot.py で確認）。

| # | 群 | dw | packet | header | 値 | 内容 |
|---|---|---|---|---|---|---|
| 1 | S | 0 | pkt4 0xBB08 ×1 | 0x40BB0801 | 0xBF | HLSQ_INVALIDATE_CMD |
| 2 | S | 2 | pkt4 0xA982 ×7 | 0x48A98207 | 0、0x70014A00、0、0、0、0、0 | SP_FS_OBJ_FIRST_EXEC_OFFSET, OBJ_START lo/hi, PVT_MEM_PARAM, PVT_MEM_ADDR lo/hi, PVT_MEM_SIZE |
| 3 | S | 10 | pkt7 0x34 ×3 | 0x70348003 | 0x720000、0x70014A00、0 | CP_LOAD_STATE6_FRAG (SB6_FS_SHADER, 1 unit) |
| 4 | A | 14 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x19C、0x7F029B | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 5 | A | 17 | pkt4 0x840A ×2 | 0x48840A02 | 0x19C、0x7F029B | GRAS_2D_RESOLVE_CNTL_1/2 |
| 6 | A | 20 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x19C、0x7F029B | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 7 | A | 23 | pkt4 0xA010 ×4 | 0x40A01004 | 0x70014A80、0、0x20、0x10 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 8 | A | 28 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71008A00、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 9 | A | 33 | pkt7 0x38 ×3 | 0x70388003 | 0x88、1、2 | CP_DRAW_INDX_OFFSET (RECTLIST, AUTO_INDEX, 1 instance, 2 vertices) |
| 10 | A | 37 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x70017044、0、0xCAFE000F | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[17] |
| 11 | A | 42 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 12 | B | 43 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x1A4、0x7F02A3 | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 13 | B | 46 | pkt4 0x840A ×2 | 0x48840A02 | 0x1A4、0x7F02A3 | GRAS_2D_RESOLVE_CNTL_1/2 |
| 14 | B | 49 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x1A4、0x7F02A3 | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 15 | B | 52 | pkt4 0xA010 ×4 | 0x40A01004 | 0x70014AA0、0、0x20、0x10 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 16 | B | 57 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71009AC0、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 17 | B | 62 | pkt7 0x38 ×3 | 0x70388003 | 0x88、1、2 | CP_DRAW_INDX_OFFSET (RECTLIST, AUTO_INDEX, 1 instance, 2 vertices) |
| 18 | B | 66 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x70017048、0、0xCAFE0010 | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[18] |
| 19 | B | 71 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |

ring[91..99] = `70BF8003 70014500 00000000 00000048 70460004 00000004 7001704C 00000000 CAFE0011`、WPTR 91 → **100**。生成器は scratchpad の `tools/d1ib.py`、dword 一覧は `d1_ib6.txt`。

**手順（R-1 の後、OOB 解除前）：**
1. 前段：R-1 の Status 成功、Reason 0、Checks 0x1F、WPTR 91、data[15..16] 正しい、R-1 の描画先 64 画素が正しいこと。RPTR / WPTR / shadow 91、ring[0..90] と既存 IB / シェーダ / data[0..16] の照合、MASK 0。不成立なら Reason 8 / 12 / 15 で未投入とする。
2. band の CPU 写像：PA 0xE1462000、0x120000 B を `MmMapIoSpaceEx(PAGE_READWRITE|PAGE_NOCACHE)` で map する。DOD の WC 写像はまだないので、属性は衝突しない。probe の最後までに unmap する。
3. 退避：band 全体（0x120000 B）を非ページプールに CPU コピーする。
4. 準備：FS2、頂点 A/B、IB6、data[17..19] = 0xFFFFFFFF、ring[91..99] を書いてバリアを置き、読み返して照合する。不一致なら投入しない。
5. MASK を再確認し、WPTR=100 を書く。fence / idle の待ちは R-1 と同じ。
6. 判定のあと、**5 秒保持**する（`KeDelayExecutionThread`、PASSIVE）。この間に画面中央へ赤橙の正方形が出るはずなので、写真を撮る。
7. 復元：退避した band を CPU で書き戻し、読み返して一致を確かめる。GPU の失敗時も、band を map できていれば必ず復元する。
8. 診断の読み取りと片付けは R-1 と同じ。

**判定（Checks）：**
- bit0：R-1 成功。
- bit1：idle、RPTR / WPTR / shadow 100、エラー割り込みなし。
- bit2：data[17..19] が 3 つとも正しい。
- bit3：四角形内の 65536 画素がすべて 0xFFFF3300（偶数行 32768、奇数行 32768 を別々に数える）。
- bit4：band 内で四角形の外にあるすべての dword が退避値と同じ。
- bit5：復元後の band が退避値と完全に一致する。
- 期待値は **0x3F**。

**診断 `GpuGmuD1`（REG_BINARY、ABI は実装側で固定）：**
- `Cp`（140 B の G2 形式）、`RChecks`、`RReason`、`Packet[9]`、`Fs[32]`、`VertA[8]`、`VertB[8]`、`IbBadCount / IbFirstBad / IbBadValue`。
- `Disp[6]`（EpiDiag から読んだ D-0 の値。順は PhysLow, PhysHigh, Width, Height, Pitch, Format）。
- `InsideEven`、`InsideOdd`、`InsideOther`、`InsideFirst`（band 内バイト位置）、`InsideValue`。
- `OutsideChanged`、`OutsideFirst`、`OutsideOld`、`OutsideNew`。
- `Edge[12]`：(411,1072)、(412,1072)、(667,1072)、(668,1072)、(412,1071)、(412,1327)、(412,1328)、(667,1327)、(412,1073)、(667,1073)、(411,1073)、(668,1073) の画素値。
- `DataBefore[3]`、`DataAfter[3]`、`CpInterrupt`、`CpProtect`、`CpStatus1`、`IbBaseLow / High`、`IbRemaining`。
- `GlobalStatus[2]`、`GlobalBefore[4]`、`GlobalAfter[4]`、`MaskBefore / AtSubmit / After`。
- `ScanCount`、`ScanFirst`、`ScanDwords`：ring 走査で 0xFFFF3300 を探す。除外は R-1 の除外に `[0x4500,0x4620)`、`[0x4A00,0x4AC0)` を加え、data は `[0x7000,0x7050)`。
- `RestoreMismatch`、`RestoreFirst`、`BandMapped`、`HoldMs`、`Checks`、`Prepared`。
- breadcrumb は 0x1900 番台（R-1 と同じ割り振り）。

**危険と対策：**
- GPU から 0xE1000000 帯への書き込みが、NoC / stage-2 で拒否される可能性がある。HLOS が普通に使う領域なので、たぶん通る。拒否された場合は、fault・hang・data の未書き込みとして判定に残る。band は CPU 側で復元する。
- 書き込み先は scissor・pitch・base の 3 つで四角形に限られる。D-1 は band の 288 page しか map しないので、band の外は GPU からそもそも見えない。
- 保持中に表示が更新されない場合（autorefresh が無効など）は、判定が 0x3F でも画面に出ない。そのときは DPU 側の問題として切り分ける。

**この後：** D-1 が通れば、次は varying（頂点ごとの色を FS で補間）と、texture（R-1 の描画先を sampler で読む）である。結果は同じ band に出して目でも確かめる。


#### 9.21.38 D-0 / D-1 の実装（v73・v74 で実行、§9.21.40）

§9.21.37 を実装した。実行値は `EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2=3`。Probe2 は 0 / 1 / 3 だけを許し、1 と 3 は Probe が上記の値と完全一致するときだけ有効。既存の Probe2=0 / 1 の手順はそのままである。両 probe を 0 に戻して flush してから処理する。

D-0 は `bdd.cxx` の POST display ownership 取得成功後に6個の DWORD を保存する。`DispSnapshotStatus` は保存前に NOT_FOUND にし、6項目の保存がすべて成功したときだけ0にする。D-1 は成功印と6項目の期待値を最初に検査し、GPU_CC / GCC / GMU / SMMU に触る前に止める。検査値は `GpuD1Display`（REG_BINARY、24 B）、`GpuD1Precondition`（DWORD、0=一致、1=欠落・不一致）に残す。不成立は `GpuProbeStatus=10`、検査結果の保存・flush 失敗は7。StartDevice 自体は D-0 の記録失敗で失敗させない。

band は外部所有 region とし、D-1 要求時だけ SMMU Enable 前に PA `0xE1462000` / 長さ `0x120000` を IOVA `0x71000000` に READ|WRITE で map する。通常の確保・ゼロ埋め・物理解放から除外し、成功時の SMMU unmap と KeepCx 時の保持には含める。CPU の一時 NC 写像は region の Va に入れない。退避用非ページプールを先に確保してから CPU map する。

R-1 成功後、同じ OOB で前段の ring / IB / shader / data / 描画先、RPTR / WPTR / shadow、MASK、外部 region を検査する。IB6（72 dw / 19 packet）、FS2、頂点 A/B、ring[91..99]、data[17..19] を準備・読み返し照合し、WPTR=100 を投入する。fenced write と idle の待ち・再送・エラー判定は R-1 と同じ。親の失敗は Reason 8、状態不一致は12、MASK 不一致は15で未投入となる。

band 全体を退避値と照合し、偶数・奇数行の画素数を別々に集計する。投入後は診断を保存・flush し、PASSIVE の `KeDelayExecutionThread` で5秒保持してから、CPU で全域を復元・読み返し照合する。GPU の失敗や後続の breadcrumb / GX 確認失敗でも、退避済みなら復元する。復元用 breadcrumb の失敗でも書き戻し・照合を省略しない。保持前の保存・flush が失敗した場合は待機を省略して復元へ進む。CPU map と退避プールは KeepCx 時も関数内で解除・解放する。その後は既存の OOB 解除、slumber、reset、rpmh_stop、GX OFF 確認、SMMU Disable へ進む。

`GpuGmuD1` は **REG_BINARY、644 B（161 DWORD）**。順序は以下。Status は NTSTATUS、ほかは ULONG。

```text
Cp (140 B、G2 形式)
RChecks, RReason, Packet[9], Fs[32], VertA[8], VertB[8]
IbBadCount, IbFirstBad, IbBadValue, Disp[6]
InsideEven, InsideOdd, InsideOther, InsideFirst, InsideValue
OutsideChanged, OutsideFirst, OutsideOld, OutsideNew, Edge[12]
DataBefore[3], DataAfter[3], CpInterrupt, CpProtect, CpStatus1
IbBaseLow, IbBaseHigh, IbRemaining
GlobalStatus[2], GlobalBefore[4], GlobalAfter[4]
MaskBefore, MaskAtSubmit, MaskAfter, ScanCount, ScanFirst, ScanDwords
RestoreMismatch, RestoreFirst, BandMapped, HoldMs, Checks, Prepared
BackupStatus, HoldStatus, RestoreStatus
```

Checks は §9.21.37 の6ビットで期待値 `0x3F`。InsideFirst / OutsideFirst / RestoreFirst は band 内バイト位置、IbFirstBad は IB 内 DWORD 位置、ScanFirst は ring 内バイト位置。Edge の順は仕様どおり。未記録・該当なしは `0xFFFFFFFF`、未実行 Status は NOT_FOUND。BandMapped は一度でも CPU map が成功したかを表し、終了時も1のまま。HoldMs は5秒待機成功時だけ5000。BackupStatus はプール確保・CPU map・退避、RestoreStatus は復元・照合とその breadcrumb の結果を含む。最初の Reason は後続の診断失敗で上書きしない。

ring の色走査は仕様の除外範囲と ring[0..99] を除く **6766 DWORD** が対象。`0xFFFF3300` の Count / First を残すが描画判定には使わない。診断は保持前に一度保存・flush し、復元結果を cleanup と keep の両方で再保存する。CP の失敗は既存の EPI_GMU_E_CP、GX OFF や teardown の失敗は既存どおり status 8 / KeepCx が優先する。

| breadcrumb | 内容 |
|---|---|
| 0x1900 / 0x1901 | CP診断用の既存2ページ map / 前段と MASK |
| 0x1902 | 元の global fault |
| 0x1908 | 退避プール確保・band の CPU map・全域退避（0x1903 より先） |
| 0x1903 | IB6・FS2・頂点・data・ring の準備と照合 |
| 0x1904 / 0x1905 / 0x1906 | MASK 再確認・WPTR=100 / fence / idle |
| 0x1910〜0x191B | RPTR、WPTR、HW_FAULT、CP_INT、PROTECT、STATUS_1、RBBM、INT0、IB1_BASE下位／上位、IB1_REM_SIZE、MASK |
| 0x1920 | 後の global fault |
| 0x1930 | 保持前の診断保存・flush、5秒待機 |
| 0x1931 / 0x1932 | band の必須復元 / 復元後の全域照合 |

ホスト shim に framebuffer の模擬領域と2パス描画の peer を追加した。ケースは成功、奇数行未描画、外側破壊、fence 未書き込み、idle / fence 時間切れ、エラー割り込み、復元時の breadcrumb 失敗、復元不一致、退避・map 失敗、前段失敗による未投入、KeepCx 時の外部 region 保持と CPU map 解除を含む。peer は GPU の shader / rasterizer を実行するものではない。IB6 は提示された dword 一覧と静的に照合し、2パスのアドレス対応・境界・画素数も計算で確認した。テスト・ビルド・版番号変更・配置・実機実行・コミットは行っていない。


#### 9.21.39 カーネルスタック対策（v74 で実行、§9.21.40）

D-1 を含む `EpiGmuBootTest` の大きなローカルを `GMU_BOOT_TRACES` にまとめた。23個の trace と setup / RSCC の可変表を非ページプールに置く。前提検査のあと、Diag・ハードウェアに触る前に確保し、確保失敗は EPI_GMU_E_NOMEM で終了する。表の初期値は読み取り専用の静的定数からコピーする。17個の trace 初期化関数は `VOID ...TraceInit(T*)` に変え、入れ子も同じ場所で初期化する。構造体の値返しや、戻り値用の大きな一時領域はカーネル側から除いた。診断 ABI は変えていない。

trace ブロックは通常の cleanup と keep の両方で、最後の診断保存後に解放する。GMU_TEST の確保失敗時も解放する。`g_KeptGmu` が保持するのは引き続き GMU_TEST とハードウェア用メモリ・map だけで、trace を指すメンバはない。PAS の checkpoint は同期呼び出しであり、ZapOwner は印、ZapRetainedMetadata は別の専用メモリなので trace の保持を必要としない。

`EpiGpuProbe` からの CX 試験は、引数・結果をまとめたコンテキストを `EpiGpuCxCallout` に渡し、`KeExpandKernelStackAndCalloutEx(..., MAXIMUM_EXPANSION_SIZE, TRUE, NULL)` の上で実行する。戻り値を必ず確認し、失敗時は CX 試験に入らず `GpuCxStatus=18` とする。GPU_CC の通常の map 解除へ進む。呼び出しの NTSTATUS は `GpuStackExpandStatus` に記録する。

- `GpuStackAtCx`（DWORD、バイト数）：callout に入った直後の `IoGetRemainingStackSize()`。callout 未実行は FFFFFFFF。
- `GpuStackMin`（DWORD、バイト数）：この CX 試験の GmuStep 入口で採った残量の最小値。原子的に更新し、試験の直前にリセットする。GmuStep 未実行は FFFFFFFF。NT 内部のすべての瞬間を測るものではない。

ホスト shim はプールを従来どおり calloc でゼロにし、固定値を返す残量 API と、直接 callout を呼ぶ拡張スタック API（失敗注入可能）を用意した。trace 確保失敗で Diag・ハードウェアに触らないケース、残量の単調な最小値、拡張失敗時の未呼び出しを追加し、確保失敗の列挙は1回分増やした。既存の KeepCx 後の擬似再起動でも trace が漏れていれば allocations.empty() の確認で検出する。

`tools/check_stack.ps1` を追加し、ビルドスクリプトの msbuild 成功直後に呼ぶ。EWDK の Hostx64/arm64 dumpbin でリンク済み sys を逆アセンブルし、名前付き関数の prologue の pre-index stp / str、即値 sub（lsl 対応）、x15 定数 → __chkstk → sub の確保量を合計する。2 KB 超を WARN、4 KB 超を FAIL / exit 1 とし、__chkstk を呼ぶ関数名は必ず表示する。解釈できない動的確保、prologue 外の確保、PDB 欠落、ツール失敗も通過させない。`stack_check=FAIL <関数名> <バイト数>` などを build.log に追記し、失敗時はビルドスクリプトを異常終了させる。

既存 v73 の sys / PDB を読み取り専用で調べた結果は、`EpiGmuBootTest` の **16448 B** で FAIL / exit 1。他の243関数にはエラー・閾値超過がなかった。これは __chkstk 分 0x3FE×16 = 16352 B に、先頭の stp による96 Bを足した値である。テキスト入力による parser の7ケース（2 KB / 4 KB 境界、即値 lsl、__chkstk、未解決レジスタ、分割 prologue、シンボル欠落）も通った。再現は `powershell -NoProfile -ExecutionPolicy Bypass -File tools/check_stack_test.ps1`。

修正後のドライバのフレームサイズは、次のビルドと stack check で確認する必要がある。ドライバおよび SMMU / GMU ホスト試験のビルド・実行、署名、配置、実機実行、版番号変更、コミットは行っていない。

#### 9.21.40 v73 / v74 の結果（D-1、2026-11-13）：GPU の描画が画面に出た

**v73（20.0.2.73、oem131）：2回とも落ちた。** D-0 は実機で `E1000000 / 0 / 1080 / 2400 / 4320 / 22（X8R8G8B8）` を記録し、§9.21.37 の値と一致した。
- 1回目は breadcrumb 0x958（stage D の書き込み #24）で止まった。bug check は **0x2B PANIC_STACK_SWITCH**（minidump 111326-10187-01）。この回は直前に、registry の書き込みミスで status 6 の空の restart が1回入っている。
- 2回目は 0xA43（stage E の書き込み #3）で止まり、新しいダンプはなかった。どちらも画面は黒いままだった。
- 原因はカーネルスタックのあふれである。ARM64 の `KERNEL_STACK_SIZE` は 0x8000。v73 の EpiGmuBootTest のフレームは `__chkstk` で 0x3FE×16 = 16352 B あった。その中身は trace のローカル 約 9.7 KB と、値で返す初期化関数の一時コピーである。そこへ StartDevice（1456 B）、EpiGpuProbe（1408 B）、GX の各段が重なっていた。
- D-1 の GPU 処理には一度も到達していない。対策は §9.21.39 のとおり。

**v74（20.0.2.74、oem132）：成功。** 机上試験の shim で `_Function_class_` が二重定義になっていたので `#ifndef` で囲んだ。それ以外のビルド修正はない。スタック検査は PASS で、最大のフレームは BddDdiStartDevice の 1456 B。
- phone を 23:46 に再起動し、EpiGpuProbe=0xBFFFFE80、EpiGpuProbe2=3 で実行した。**GpuGmuStatus 0、NtStatus 0**。KeepCx、DisableStatus、FaultStatus は 0、Step は 0xFFFF。phone は落ちていない。
- **画面中央に赤橙の正方形が約5秒出て、元に戻ったことを目で確認した。**
- スタック：GpuStackExpandStatus 0、GpuStackAtCx 0x11F60、GpuStackMin 0x11478。拡張したスタックの上で、CX 試験全体の使用量は約 2.8 KB だった。

**GpuGmuD1（644 B）：**
- Cp：Attempted 1、Reason 0、WptrWrites 1。WPTR は 0x5B → 0x64（91 → 100）、RPTR と shadow も 100。RBBM_STATUS 1、INT_STATUS 0、CP_HW_FAULT 0。
- RChecks 0x1F（同じ実行の R-1 も 64 画素で成功）。Packet は書いた値と一致した。IbBadCount 0。Disp は D-0 の値と同じ。
- **InsideEven 32768、InsideOdd 32768、InsideOther 0**。つまり 65536 画素がすべて 0xFFFF3300。**OutsideChanged 0**（band 0x120000 B のうち、四角形の外は退避値と同じ）。
- Edge：(411,1072) 0、(412,1072) FFFF3300、(667,1072) FFFF3300、(668,1072) 0、(412,1071) 0、(412,1327) FFFF3300、(412,1328) 0、(667,1327) FFFF3300、(412,1073) FFFF3300、(667,1073) FFFF3300、(411,1073) 0、(668,1073) 0。restart 中の画面は黒（0）だった。
- data[17..19] = 0xCAFE000F / 10 / 11。
- CP_INTERRUPT、CP_PROTECT、CP_STATUS_1 は 0。IB1_BASE は 0x70014500、REM 0。global fault は前後とも 0、MASK は 0 / 0 / 0。
- ring の走査は 6766 dw で 0xFFFF3300 が 0 個。
- BackupStatus、HoldStatus、RestoreStatus は 0。HoldMs 5000。**RestoreMismatch 0**。
- **Checks 0x3F**、Prepared 1。
- context bank の FSR 0x400 / FSYNR 0x000F001B は、これまでと同じ古い記録である。

**結論：** GPU の 3D パイプラインで描いた画素を、DPU が表示している framebuffer（PA 0xE1000000、pitch 4320）に書けた。画面にも出た。
- pitch 4320 は 64 B に揃わないが、pitch 8640 の 2 パス（偶数行と、8 画素ずらした奇数行）で正確に描けた。
- GPU から Display Reserved 領域への書き込みは、NoC / stage-2 で拒否されなかった。
- 赤橙（R=FF、G=33）として表示された。BGRX の framebuffer に WZYX の RGBA8 で書くと、FS の x→B、z→R になる。
- 次は varying（頂点ごとの色）と texture（R-1 の描画先を sampler で読む）。

#### 9.21.41 V-1 の提案：varying で色を補間した三角形を画面に描く（文章仕様、未実装）

D-1 と同じ band と 2 パス方式で、頂点ごとに色を持つ三角形を描く。VS から FS へ varying を渡し、FS の `bary.f` で補間する最初の段階である。同時に、初めて RECTLIST ではなく **TRILIST** を使う。

**なぜ三角形か：** RECTLIST の varying は、Mesa の blit（`r3d_common`）で `VPC_VARYING_PS_REPL_MODE(0) = 2<<2 | 1` としているとおり、成分 0 を x 方向、成分 1 を y 方向に point sprite 式で補間する特殊な扱いになる。一般の varying 補間（重心座標）は、三角形でないと確かめられない。

**変更する状態（Mesa `tu6_emit_vpc` / `tu6_emit_fs_inputs` / `tu6_emit_xs` に合わせる）：**
- VFD：属性を 2 つにする。頂点は 32 B で、`pos(x, y, 0, 1)` のあとに `color(x, y, z, w)` が続く。`VFD_CONTROL_0` を 0x201（FETCH 1、DECODE 2）にし、`VFD_DECODE[1]` は OFFSET 16、形式は [0] と同じとする。`VFD_DEST_CNTL[1]` は r1.xyzw。
- VS：R-1 の VS（`nop; end`）をそのまま使う。VFD が r0 に位置、r1 に色を置き、VS はそれを出力する。`SP_VS_CTRL_REG0` の FULLREGFOOTPRINT を 1 → 2 にする。
- VS の出力と VPC の配置（Mesa と同じく、varying を先、位置を最後に置く）：
  - var0 は r1.xyzw で loc 0..3、var1 は r0.xyzw（位置）で loc 4..7。
  - `SP_VS_OUT_REG[0]` = 0x0F000F04、`SP_VS_VPC_DST_REG[0]` = 0x400、`SP_VS_PRIMITIVE_CNTL.OUT` = 2。
  - `VPC_VS_PACK` = STRIDE 8 / POSITIONLOC 4 / PSIZELOC 0xFF。`PC_VS_OUT_CNTL.STRIDE_IN_VPC` = 8。
- VPC から FS への入力：`VPC_VAR_DISABLE[0]` = ~0xF、`VPC_CNTL_0` = NUMNONPOSVAR 4 | VARYING | PRIMIDLOC / VIEWIDLOC 0xFF。INTERP_MODE と PS_REPL_MODE は R-1 の 0（smooth、置換なし）のままとする。
- FS の入力：
  - `HLSQ_CONTROL_3_REG.IJ_PERSP_PIXEL` を r0.x にする（r0.x / r0.y に i / j が入る）。
  - `GRAS_CNTL` と `RB_RENDER_CONTROL0` に IJ_PERSP_PIXEL を立て、RB 側には UNK10（varying 有効）も立てる。
  - `SP_FS_PREFETCH_CNTL` の IJ_WRITE_DISABLE を外す。`HLSQ_FS_CNTL_0.VARYINGS` と `SP_FS_CTRL_REG0.VARYING` を立てる。
- FS3：
  - 命令は `(rpt3)bary.f (ei)r1.x, (r)0, r0.x`、`(rpt5)nop`、`end`。loc 0..3 を r1.x..w に補間し、`SP_FS_OUTPUT_REG[0]` を r1.x にする。FULLREGFOOTPRINT は 2。
  - bary.f の符号化は ir3-cat2.xml（`#instruction-cat2-2src-input`、opc 53..58 = 111001、bit50 = 0）による。生成器は disasm.c の既知例 `47308a02_00002000 = (rpt2)bary.f (ei)r0.z, (r)0, r0.x` と一致することを assert で確かめている。
  - dword は `00002000 47308B04 00000000 00000500 00000000 03000000`、残り 0（32 dw）。
- 描画：`CP_DRAW_INDX_OFFSET` を TRILIST（0x84）、3 頂点にする。`GRAS_SU_CNTL` = 0 なので cull しない。位置は R-1 と同じく viewport 変換なしの画素座標。

**三角形（パス A の view 座標。パス B は x を +8 する）：**

| 頂点 | 位置 (x, v) | 色 | VB の color (x, y, z, w) |
|---|---|---|---|
| 0 | (540, 0) | 赤 | (0, 0, 1, 1) |
| 1 | (412, 128) | 緑 | (0, 1, 0, 1) |
| 2 | (668, 128) | 青 | (1, 0, 0, 1) |

- R-1 / D-1 で確かめた成分順（x が最下位バイト = B）に合わせ、color は (B, G, R, A) の順に置く。
- 画面上では、行 1072..1327、列 412..667 の箱に、高さ 256 の三角形として出る（v の 1 行が実際の 2 行になる）。頂点は上が赤、左下が緑、右下が青。

**配置：**

| 項目 | 場所 | 内容 |
|---|---|---|
| IB7 | 0x70015100（115 dw、37 packet） | 下表 |
| FS3 | 0x70015400（32 dw） | 上記 |
| 頂点 A | 0x70015480（24 dw） | `44070000 0 0 3F800000 0 0 3F800000 3F800000  43CE0000 43000000 0 3F800000 0 3F800000 0 3F800000  44270000 43000000 0 3F800000 3F800000 0 0 3F800000` |
| 頂点 B | 0x70015500（24 dw） | 頂点 A の x を +8 したもの：先頭は `44090000`、`43D20000`、`44290000` |
| data[20..22] | 0x70017050 / 54 / 58 | 0xCAFE0012 / 0xCAFE0013 / 0xCAFE0014 |

**IB7：** R-1 と D-1 の状態はそのまま残る。D-1 と同じ OOB 内で続けて実行し、CP は reset しない。IB7 は差分だけを書く。44 個の pkt4 register はすべて CP_PROTECT の範囲外（prot.py で確認）。

| # | 群 | dw | packet | header | 値 | 内容 |
|---|---|---|---|---|---|---|
| 1 | S | 0 | pkt4 0xBB08 ×1 | 0x40BB0801 | 0xBF | HLSQ_INVALIDATE_CMD |
| 2 | S | 2 | pkt4 0xA800 ×1 | 0x40A80001 | 0x100100 | SP_VS_CTRL_REG0 (FULLREGFOOTPRINT=2, MERGEDREGS) |
| 3 | S | 4 | pkt7 0x32 ×3 | 0x70328003 | 0x620000、0x70014800、0 | CP_LOAD_STATE6_GEOM (SB6_VS_SHADER, 1 unit, R-1 VS) |
| 4 | S | 8 | pkt4 0xA980 ×1 | 0x40A98001 | 0x81400100 | SP_FS_CTRL_REG0 (FULLREGFOOTPRINT=2, VARYING, UNK24, b31) |
| 5 | S | 10 | pkt4 0xA982 ×7 | 0x48A98207 | 0、0x70015400、0、0、0、0、0 | SP_FS_OBJ_FIRST_EXEC_OFFSET, OBJ_START lo/hi, PVT_MEM_* |
| 6 | S | 18 | pkt7 0x34 ×3 | 0x70348003 | 0x720000、0x70015400、0 | CP_LOAD_STATE6_FRAG (SB6_FS_SHADER, 1 unit) |
| 7 | S | 22 | pkt4 0xA000 ×1 | 0x48A00001 | 0x201 | VFD_CONTROL_0 (FETCH_CNT=1, DECODE_CNT=2) |
| 8 | S | 24 | pkt4 0xA092 ×2 | 0x40A09202 | 0xC8200200、1 | VFD_DECODE[1] INSTR (IDX0, OFFSET 16, R32G32B32A32_FLOAT), STEP_RATE |
| 9 | S | 27 | pkt4 0xA0D1 ×1 | 0x48A0D101 | 0x4F | VFD_DEST_CNTL_INSTR[1] (r1.xyzw) |
| 10 | S | 29 | pkt4 0xA802 ×2 | 0x48A80202 | 2、0xF000F04 | SP_VS_PRIMITIVE_CNTL (OUT=2), SP_VS_OUT_REG[0] (A=r1 xyzw, B=r0 xyzw) |
| 11 | S | 32 | pkt4 0xA813 ×1 | 0x48A81301 | 0x400 | SP_VS_VPC_DST_REG[0] (OUTLOC0=0, OUTLOC1=4) |
| 12 | S | 34 | pkt4 0x9301 ×1 | 0x40930101 | 0xFF0408 | VPC_VS_PACK (STRIDE=8, POSITIONLOC=4, PSIZELOC=0xFF) |
| 13 | S | 36 | pkt4 0x9B01 ×1 | 0x489B0101 | 8 | PC_VS_OUT_CNTL (STRIDE_IN_VPC=8) |
| 14 | S | 38 | pkt4 0x9212 ×4 | 0x40921204 | 0xFFFFFFF0、0xFFFFFFFF、0xFFFFFFFF、0xFFFFFFFF | VPC_VAR_DISABLE[0..3] (loc 0..3 enabled) |
| 15 | S | 43 | pkt4 0x9304 ×1 | 0x40930401 | 0xFF01FF04 | VPC_CNTL_0 (NUMNONPOSVAR=4, VARYING, PRIMIDLOC/VIEWIDLOC=0xFF) |
| 16 | S | 45 | pkt4 0xA99E ×1 | 0x40A99E01 | 0 | SP_FS_PREFETCH_CNTL (COUNT=0, IJ write enabled) |
| 17 | S | 47 | pkt4 0xB980 ×1 | 0x48B98001 | 2 | HLSQ_FS_CNTL_0 (THREAD64, VARYINGS) |
| 18 | S | 49 | pkt4 0xB984 ×1 | 0x40B98401 | 0xFCFCFC00 | HLSQ_CONTROL_3_REG (IJ_PERSP_PIXEL=r0.x) |
| 19 | S | 51 | pkt4 0x8005 ×1 | 0x40800501 | 1 | GRAS_CNTL (IJ_PERSP_PIXEL) |
| 20 | S | 53 | pkt4 0x8809 ×1 | 0x48880901 | 0x401 | RB_RENDER_CONTROL0 (IJ_PERSP_PIXEL, UNK10) |
| 21 | S | 55 | pkt4 0xA98E ×1 | 0x48A98E01 | 4 | SP_FS_OUTPUT_REG[0] (REGID=r1.x) |
| 22 | A | 57 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x19C、0x7F029B | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 23 | A | 60 | pkt4 0x840A ×2 | 0x48840A02 | 0x19C、0x7F029B | GRAS_2D_RESOLVE_CNTL_1/2 |
| 24 | A | 63 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x19C、0x7F029B | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 25 | A | 66 | pkt4 0xA010 ×4 | 0x40A01004 | 0x70015480、0、0x60、0x20 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 26 | A | 71 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71008A00、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 27 | A | 76 | pkt7 0x38 ×3 | 0x70388003 | 0x84、1、3 | CP_DRAW_INDX_OFFSET (TRILIST, AUTO_INDEX, 1 instance, 3 vertices) |
| 28 | A | 80 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x70017050、0、0xCAFE0012 | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[20] |
| 29 | A | 85 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 30 | B | 86 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x1A4、0x7F02A3 | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 31 | B | 89 | pkt4 0x840A ×2 | 0x48840A02 | 0x1A4、0x7F02A3 | GRAS_2D_RESOLVE_CNTL_1/2 |
| 32 | B | 92 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x1A4、0x7F02A3 | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 33 | B | 95 | pkt4 0xA010 ×4 | 0x40A01004 | 0x70015500、0、0x60、0x20 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 34 | B | 100 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71009AC0、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 35 | B | 105 | pkt7 0x38 ×3 | 0x70388003 | 0x84、1、3 | CP_DRAW_INDX_OFFSET (TRILIST, AUTO_INDEX, 1 instance, 3 vertices) |
| 36 | B | 109 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x70017054、0、0xCAFE0013 | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[21] |
| 37 | B | 114 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |

ring[100..108] = `70BF8003 70015100 00000000 00000073 70460004 00000004 70017058 00000000 CAFE0014`、WPTR 100 → **109**。生成器は scratchpad の `tools/v1ib.py`、dword 一覧は `v1_ib7.txt`。

**期待画像（カーネルでは整数だけで計算する。浮動小数は使わない）：**
- 座標を 2 倍して整数にする。画素（列 c、view 行 v）の中心は (2c+1, 2v+1)。頂点は P0 = (1080, 0)、P1 = (824, 256)、P2 = (1336, 256)。
- 辺関数は `E(a, b, p) = (b.x−a.x)(p.y−a.y) − (b.y−a.y)(p.x−a.x)` とする。重みは w0 = E(P1, P2, p)、w1 = E(P2, P0, p)、w2 = E(P0, P1, p)。符号は面積 E(P1, P2, P0) が正になる向きにそろえ、面積 AREA = **131072**。
- 期待色：R = (510·w0 + AREA) / (2·AREA)、G は w1、B は w2 で同じ式（切り捨て除算）。X は 0xFF。期待 dword は `0xFF000000 | R<<16 | G<<8 | B`。
- 画素の分類：画素の正方形を 1 画素ずつ広げた 4 隅 (2c−2, 2v−2)、(2c+4, 2v−2)、(2c−2, 2v+4)、(2c+4, 2v+4) で重みを調べる。
  - core-in：4 隅すべてで w0, w1, w2 ≥ 0。
  - core-out：ある 1 辺について 4 隅すべてが負。
  - edge：それ以外。辺上の画素は塗るかどうかが規則次第なので、判定に使わない。
- 箱の中（列 412..667、v 0..127）の数は、各パリティで core-in **15500**、edge 1768、core-out 15500。偶数行（パス A）と奇数行（パス B）は同じ期待値になる（行 Y0+2v と Y0+2v+1 が同じ v）。
- 許容誤差：core-in の画素は、B / G / R の各成分が期待値から ±2 以内、X バイトが 0xFF であること。
- 標本（偶数行。奇数行は +1 行で同じ値）：

| 列 | v | 行 | 期待値 |
|---|---|---|---|
| 540 | 85 | 1242 | 0xFF555556（重心付近） |
| 540 | 6 | 1084 | 0xFFF20607（赤の頂点付近） |
| 420 | 124 | 1320 | 0xFF07F305（緑の頂点付近） |
| 660 | 124 | 1320 | 0xFF0704F4（青の頂点付近） |
| 540 | 124 | 1320 | 0xFF077C7D（底辺の中点付近） |
| 476 | 100 | 1272 | 0xFF37A325 |

**probe：** `EpiGpuProbe2` の bit2 を V-1 とする。V-1 は bit0（R-1）と bit1（D-1）を必要とし、実行値は Probe 0xBFFFFE80 + Probe2 **7**。許す組み合わせは Probe2 ∈ {0, 1, 3, 7} だけ（1 / 3 / 7 は Probe 0xBFFFFE80 のときだけ）。それ以外は status 6。D-0 の Disp 照合は D-1 と共通。

**手順（D-1 の復元の後、OOB 解除前）：**
1. 前段：D-1 の Status 成功、Reason 0、Checks 0x3F、WPTR 100、data[17..19] 正しい、RestoreMismatch 0。RPTR / WPTR / shadow 100、ring[0..99] と既存 IB / シェーダ / 頂点 / data[0..19] の照合、MASK 0。不成立なら Reason 8 / 12 / 15 で未投入とする。
2. band：D-1 の map をそのまま使う（D-1 の終わりで unmap する実装なら、同じ手順で map し直す）。D-1 の復元後の band 全体を、改めて退避する。
3. 準備：FS3、頂点 A/B、IB7、data[20..22] = 0xFFFFFFFF、ring[100..108] を書いてバリアを置き、読み返して照合する。不一致なら投入しない。
4. MASK を再確認し、WPTR=109 を書く。fence / idle の待ちは D-1 と同じ。
5. 判定のあと **5 秒保持**する。画面中央に、上が赤、左下が緑、右下が青の三角形が出るはずなので、写真を撮る。
6. 復元と照合は D-1 と同じ。GPU の失敗時も、band を map できていれば必ず復元する。

**判定（Checks）：**
- bit0：D-1 成功（前段の条件すべて）。
- bit1：idle、RPTR / WPTR / shadow 109、エラー割り込みなし。
- bit2：data[20..22] が 3 つとも正しい。
- bit3：core-in が偶数行・奇数行とも 15500 画素すべて許容内。
- bit4：band 内で、箱の外の dword と箱の中の core-out の dword が、すべて退避値と同じ。
- bit5：復元後の band が退避値と完全に一致する。
- 期待値は **0x3F**。

**診断 `GpuGmuV1`（REG_BINARY、ABI は実装側で固定）：**
- `Cp`（G2 形式）、`DChecks`、`DReason`、`Packet[9]`、`Fs[32]`、`VertA[24]`、`VertB[24]`、`IbBadCount / IbFirstBad / IbBadValue`。
- `CoreEven`、`CoreOdd`（許容内の core-in 画素数）、`CoreBad`、`CoreFirst`（band 内バイト位置）、`CoreValue`、`CoreExpected`、`MaxErr[3]`（core-in 全体での B / G / R の最大誤差の絶対値）。
- `EdgeChanged`、`EdgeSame`：edge 画素のうち、退避値から変わった数と変わらない数（情報のみ）。
- `OutsideChanged`、`OutsideFirst`、`OutsideOld`、`OutsideNew`。
- `Sample[12]`：上の 6 標本の偶数行と奇数行の値（標本ごとに偶数、奇数の順）。
- `DataBefore[3]`、`DataAfter[3]`、`CpInterrupt`、`CpProtect`、`CpStatus1`、`IbBaseLow / High`、`IbRemaining`。
- `GlobalStatus[2]`、`GlobalBefore[4]`、`GlobalAfter[4]`、`MaskBefore / AtSubmit / After`。
- `ScanCount`、`ScanFirst`、`ScanDwords`：ring の走査で、上位バイトが 0xFF で 0xFFFFFFFF でない dword（RB の書き込みに見えるもの）を数える。除外は D-1 の除外に `[0x5100, 0x52CC)`、`[0x5400, 0x5560)` を加え、ring packet は `off < 109×4`、data は `[0x7000, 0x705C)` とする。期待値は 0。
- `RestoreMismatch`、`RestoreFirst`、`HoldMs`、`Checks`、`Prepared`、`BackupStatus`、`HoldStatus`、`RestoreStatus`。
- breadcrumb は 0x1A00 番台（D-1 の 0x1900 番台と同じ割り振り）。

**危険と対策：**
- 初めて三角形を描く。RECTLIST では使わなかった setup（辺の計算・重心座標）の state が不足している場合、何も描かれないか、hang する。その場合は bit1 / bit2 と data の値で分かる。書き込み先は D-1 と同じく scissor で箱に限られ、band の外は GPU から見えない。
- varying の配置が誤っていると、色が違う（成分の入れ替わり、0 や 1 に張り付く）か、位置まで壊れる。`Sample` と `MaxErr` で、どの成分がどうずれたかが分かる。
- bary.f の結果が出る前に `end` に達する時間関係の問題に備えて、R-1 と同じ `(rpt5)nop` を残す。

**この後：** V-1 が通れば T-1（texture）である。R-1 の描画先（0x70014C00、16 × 16）を texture として、`SP_FS_PREFETCH`（または `sam`）で読み、同じ band に拡大して出す。varying で texcoord を渡すので、V-1 の配置をそのまま使う。

#### 9.21.42 V-1 の実装（実機未実行）

§9.21.41 を実装した。実行値は `EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2=7`。Probe2 は 0 / 1 / 3 / 7 だけを許し、0以外は Probe が上記と完全一致するときだけ有効。bit2 は R-1 / D-1 を必須とし、D-0 の表示情報検査とワンショット解除も D-1 と共通である。V-1 を要求しない既存の手順は変更しない。

D-1 が Status 成功、Reason 0、Checks 3F、WPTR 100、data[17..19] 一致、RestoreMismatch 0、RestoreStatus 成功となった場合だけ、OOB 解除前に続ける。ring[0..99] と既存 IB / shader / 頂点 / data[0..19]、R-1 の描画先、RPTR / WPTR / shadow 100、MASK 0、外部 region と表示情報を再確認する。親の失敗は Reason 8、前段の状態不一致は12、MASK 不一致は15で未投入になる。

SMMU region は D-1 の外部 band を共有し、新しい map 要求は増やさない。D-1 は CPU map と退避プールをすでに解放しているため、V-1 で同じ band を CPU に map し直し、復元後の内容を改めて退避する。IB7（115 dw / 37 packet）、FS3（32 dw）、頂点 A/B（24 dwずつ）、ring[100..108]、data[20..22] の準備と照合後、WPTR=109 を投入する。fenced write の再送と1秒の idle 待ちは D-1 と同じ。

期待画像は浮動小数を使わない。符号をそろえた3辺の重みを、倍精度座標 X/Y に対して `w0=512*(256-Y)`、`w1=256*(1080+Y-X)`、`w2=256*(X+Y-1080)` と計算する。これは仕様の辺関数を展開したもので、面積は131072。広げた4隅で core-in / core-out / edge を分類し、core-in だけ色を比較する。B/G/R は各成分 ±2、X は FF を要求する。箱の外と core-out は退避値との完全一致を要求し、edge の変化は情報だけにする。

判定後は診断を保存・flush して5秒保持し、退避した band を必ず復元・照合する。breadcrumb や GX 確認が途中で失敗しても、退避済みなら復元を省略しない。保持前の保存・flush 失敗は待機を省略して復元へ進む。CPU map と退避プールは KeepCx 時も解除・解放する。V-1 の trace は `GMU_BOOT_TRACES` のメンバとしてプールに置き、ポインタで初期化する。カーネルのスタック上には作らない。CP 失敗と teardown の結果の優先順位は D-1 と同じである。

`GpuGmuV1` は **REG_BINARY、768 B（192 DWORD）**。すべて ULONG / NTSTATUS で、以下の順。表示情報は親の GpuGmuD1.Disp[6] に残る。

```text
Cp (140 B、G2 形式)
DChecks, DReason, Packet[9], Fs[32], VertA[24], VertB[24]
IbBadCount, IbFirstBad, IbBadValue
CoreEven, CoreOdd, CoreBad, CoreFirst, CoreValue, CoreExpected, MaxErr[3]
EdgeChanged, EdgeSame, OutsideChanged, OutsideFirst, OutsideOld, OutsideNew, Sample[12]
DataBefore[3], DataAfter[3], CpInterrupt, CpProtect, CpStatus1
IbBaseLow, IbBaseHigh, IbRemaining
GlobalStatus[2], GlobalBefore[4], GlobalAfter[4]
MaskBefore, MaskAtSubmit, MaskAfter, ScanCount, ScanFirst, ScanDwords
RestoreMismatch, RestoreFirst, HoldMs, Checks, Prepared
BackupStatus, HoldStatus, RestoreStatus
```

Checks は仕様の6ビット、期待値3F。CoreEven / Odd は許容内の core-in の個数で、各15500が目標。MaxErr は B/G/R 順。Sample は仕様の6標本ごとに偶数行、奇数行の順で12語。CoreFirst / OutsideFirst / RestoreFirst は band 内バイト位置、IbFirstBad は IB 内 DWORD 位置、ScanFirst は ring 内バイト位置。未記録・該当なしは FFFFFFFF、未実行 Status は NOT_FOUND。最初の Reason は後続の診断失敗で上書きしない。

ring 走査は仕様の範囲を除く **6551 DWORD** を調べ、上位バイトが FF で FFFFFFFF ではない語を数える。これは情報のみで Checks に加えない。保持前に一度診断を保存し、復元結果を cleanup と keep の両方で再保存する。

| breadcrumb | 内容 |
|---|---|
| 0x1A00 / 0x1A01 | CP診断用2ページ map / 前段と MASK |
| 0x1A02 | 元の global fault |
| 0x1A08 | 退避プール確保・band の CPU map・退避（0x1A03 より先） |
| 0x1A03 | IB7・FS3・頂点・data・ring の準備と照合 |
| 0x1A04 / 0x1A05 / 0x1A06 | MASK 再確認・WPTR=109 / fence / idle |
| 0x1A10〜0x1A1B | RPTR、WPTR、HW_FAULT、CP_INT、PROTECT、STATUS_1、RBBM、INT0、IB1_BASE下位／上位、IB1_REM_SIZE、MASK |
| 0x1A20 | 後の global fault |
| 0x1A30 | 保持前の診断保存・flush、5秒待機 |
| 0x1A31 / 0x1A32 | band の必須復元 / 復元後の全域照合 |

IB7 は文書の表から組み立て、提示された v1_ib7.txt の115語と一致することを静的に確認した。header の parity、37 packet / 44 register、CP_PROTECT 範囲外、標本6点、core-in 15500 / edge 1768 / core-out 15500（各パリティ）、768 B の ABI、6551語の走査範囲も確認した。

shim は独立した一般の外積で色を計算する peer を追加した。これは shader ISA や rasterizer の実行ではない。試験ケースは成功、±2 / ±3、alpha 不一致、片側パス未描画、箱外・core-out 破壊、edge の判定除外、標本と MaxErr、準備時の読み返し破壊、前段・MASK・map・退避失敗、fence 再送・時間切れ、idle 時間切れ、エラー割り込み、途中の GX / breadcrumb / 診断保存失敗、最初の Reason、復元不一致、走査境界、D-1 失敗時の未実行、旧モードと KeepCx を含む。ドライバ／ホスト試験のビルド・実行、版番号変更、署名、配置、実機実行、コミットは行っていない。

#### 9.21.43 A-1 の提案：回る四角（毎フレーム投入するアニメーション、文章仕様、未実装）

V-1 の三角形描画を毎フレーム繰り返して、4 隅に色を付けた正方形を回す。初めての「連続投入」の段階で、CPU と GPU の同期（fence 待ち）、毎フレームの頂点更新、ring の連続使用を確かめる。表示は D-1 / V-1 と同じ band と 2 パス方式で行う。

**前提の事実：**
- ring は 32 KB（`CP_RB_CNTL` = 0x20C、BUFSZ 12。§9.20.1）で、IOVA 0x70010000..0x70018000 全体が ring である。0x4000 以降には IB5 などを置いているので、**ring packet は dword 4096 未満に収め、折り返さない**。A-1 の packet は 1 フレーム 9 dw で、241 フレームで dword 109..2277 を使い、WPTR は 2278 で終わる。折り返し（WPTR を 0 に戻す処理）は、IB を ring の外に移す後の段階で扱う。
- 状態は V-1 の IB7 が設定したもの（VFD 2 属性、VPC、bary.f の FS3、TRILIST）をそのまま使う。A-1 で新しく書く register は、IB8 の 14 個だけ（すべて D-1 / V-1 と同じ register。prot.py で確認済み）。

**絵：**
- 箱（列 412..667、行 1072..1327）全体を、まず暗い灰色（0.125 → 0xFF202020）の三角形 2 枚で塗る。続けて、4 隅が赤・緑・青・白の正方形を三角形 2 枚 (0,1,2)、(0,2,3) で描く。1 回の draw は 12 頂点で、背景が先、正方形が後である。同じ draw 内では primitive の順に書かれるので、正方形が上に出る。背景で毎フレーム箱全体を塗り直すため、前のフレームを消す処理は要らない。
- 正方形は、実際の画素で一辺 160、中心は (540, 行 1200)。view 座標では、中心が (540, v 64)、隅は物理座標のずれ (dx, dy) を角度 θ だけ回して `x = 540 + dx'`、`v = 64 + dy'/2` とする（v の 1 行が実際の 2 行なので、y を半分にすると画面では正方形のまま回る）。0° のとき、隅 0..3 は左上 (460, 24)・右上 (620, 24)・右下 (620, 104)・左下 (460, 104) で、色は赤・緑・青・白。
- 角度は 3° 刻みで 120 段階とする。表 `GmuA1Table[120][12]` は、角度ごとに隅 0..3 の `xA, xB (= xA+8), v` を float の bit 列で持つ。カーネルでは浮動小数を計算せず、表の値を VB にコピーするだけにする。表は生成器が出力する（下記）。

**配置：**

| 項目 | 場所 | 内容 |
|---|---|---|
| IB8 | 0x70015600（61 dw、18 packet） | 下表。全フレーム共通で、一度だけ書く |
| VB A | 0x70015800（96 dw = 12 頂点 × 32 B） | dw 0..47 は背景（固定）、dw 48..95 は正方形（毎フレーム書き換える） |
| VB B | 0x70015A00（96 dw） | VB A の x を +8 したもの |
| data[23..24] | 0x7001705C / 60 | パス A / B の PC_CCU_FLUSH_COLOR_TS：0xCAFE0015 / 0xCAFE0016（毎フレーム同じ値） |
| data[25] | 0x70017064 | フレームの fence：`0xA1000000 | f` |

- VB の 1 頂点は `x, v, 0, 1.0, B, G, R, 1.0`（V-1 と同じ）。
- 背景の頂点（パス A）は、(412,0)(668,0)(668,128) と (412,0)(668,128)(412,128)。色の dword は `3E000000 3E000000 3E000000 3F800000`。
- 正方形の 6 頂点は、隅 0,1,2,0,2,3 の順。色の dword は隅ごとに次のとおり：
  - 赤 `0 0 3F800000 3F800000`
  - 緑 `0 3F800000 0 3F800000`
  - 青 `3F800000 0 0 3F800000`
  - 白 `3F800000 3F800000 3F800000 3F800000`

**IB8：**

| # | 群 | dw | packet | header | 値 | 内容 |
|---|---|---|---|---|---|---|
| 1 | C | 0 | pkt7 0x46 ×1 | 0x70460001 | 0x31 | CP_EVENT_WRITE CACHE_INVALIDATE (VB is rewritten by the CPU every frame) |
| 2 | C | 2 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 3 | A | 3 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x19C、0x7F029B | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 4 | A | 6 | pkt4 0x840A ×2 | 0x48840A02 | 0x19C、0x7F029B | GRAS_2D_RESOLVE_CNTL_1/2 |
| 5 | A | 9 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x19C、0x7F029B | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 6 | A | 12 | pkt4 0xA010 ×4 | 0x40A01004 | 0x70015800、0、0x180、0x20 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 7 | A | 17 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71008A00、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 8 | A | 22 | pkt7 0x38 ×3 | 0x70388003 | 0x84、1、0xC | CP_DRAW_INDX_OFFSET (TRILIST, AUTO_INDEX, 1 instance, 12 vertices) |
| 9 | A | 26 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x7001705C、0、0xCAFE0015 | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[23] |
| 10 | A | 31 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 11 | B | 32 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x1A4、0x7F02A3 | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 12 | B | 35 | pkt4 0x840A ×2 | 0x48840A02 | 0x1A4、0x7F02A3 | GRAS_2D_RESOLVE_CNTL_1/2 |
| 13 | B | 38 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x1A4、0x7F02A3 | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 14 | B | 41 | pkt4 0xA010 ×4 | 0x40A01004 | 0x70015A00、0、0x180、0x20 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 15 | B | 46 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71009AC0、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 16 | B | 51 | pkt7 0x38 ×3 | 0x70388003 | 0x84、1、0xC | CP_DRAW_INDX_OFFSET (TRILIST, AUTO_INDEX, 1 instance, 12 vertices) |
| 17 | B | 55 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x70017060、0、0xCAFE0016 | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[24] |
| 18 | B | 60 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |

- 先頭の CACHE_INVALIDATE は必須である。CPU が毎フレーム VB を書き換えるので、UCHE に古い頂点が残っていると前のフレームの絵が出る。
- フレーム f の ring packet は `70BF8003 70015600 00000000 0000003D 70460004 00000004 70017064 00000000 (0xA1000000|f)`。CACHE_FLUSH_TS で data[25] に f を書く。

**手順（V-1 の復元の後、OOB 解除前）：**
1. 前段：V-1 の Status 成功、Reason 0、Checks 0x3F、WPTR 109、data[20..22] 正しい。RPTR / WPTR / shadow 109、ring[0..108] と既存 IB / シェーダ / 頂点 / data[0..22] の照合、**ring[109..2277] がすべて 0**、MASK 0。不成立なら Reason 8 / 12 / 15 で未投入とする。
2. band の map と退避は V-1 と同じ（V-1 の復元後の band を改めて退避する）。
3. 準備：IB8、VB A/B（背景 + 角度 0 の正方形）、data[23..25] = 0xFFFFFFFF を書いて読み返し、照合する。
4. フレーム f = 0..240 について、次を繰り返す（f = 240 が最後のフレームで、表の index は `f % 120`。最後は角度 0 に戻る）：
   1. f > 0 なら、VB A/B の dw 48..95 に表 `f % 120` の正方形を書く（xA を A に、xB を B に。色と 0 / 1.0 は固定）。
   2. バリアを置き、ring[109 + 9f .. 117 + 9f] に packet を書き、もう一度バリアを置いて、WPTR = 109 + 9(f+1) を書く。
   3. data[25] == `0xA1000000|f` かつ RPTR == WPTR になるまで待つ。1 フレームの上限は 100 ms。超えたら Reason（新番号）を記録して繰り返しを止め、復元に進む。
   4. 待ちが済んだら、`KeDelayExecutionThread` で 16 ms 待つ（PASSIVE）。Windows の timer 分解能では 16〜32 ms になるので、全体で 4〜8 秒程度回る。
5. 最後のフレームのあとで判定し、**2 秒保持**してから復元する。保持中の画面は、角度 0 の正方形が止まった状態になる。回っている間に動画を撮る。
6. 復元と照合は D-1 と同じ。途中で止まった場合も、band を map できていれば必ず復元する。

**最後のフレーム（角度 0）の期待画像（整数だけで計算）：**
- 正方形の隅は整数（2 倍座標で (920, 48)、(1240, 48)、(1240, 208)、(920, 208)）。期待色は V-1 と同じ重みの式で、画素中心が入る方の三角形の 3 隅の色から求める。対角線上ではどちらの三角形でも同じ値になる。
- 分類（各パリティ。偶数行と奇数行で同じ）：
  - 正方形の core-in は `461 ≤ 列 ≤ 618` かつ `25 ≤ v ≤ 102` で、**12324** 画素。
  - 背景の core は `列 ≤ 458` または `列 ≥ 621` または `v ≤ 22` または `v ≥ 105` で、**19484** 画素。期待値は 0xFF202020。
  - それ以外の 960 画素は辺の上なので判定に使わない。箱の中で合計 32768。
- 許容誤差は B / G / R の各成分 ±2、X バイトは 0xFF。
- 標本（偶数行）：

| 列 | v | 行 | 期待値 |
|---|---|---|---|
| 540 | 64 | 1200 | 0xFF7F0181（中心） |
| 463 | 27 | 1126 | 0xFFF9060B（赤の隅付近） |
| 616 | 27 | 1126 | 0xFF06EE0B（緑の隅付近） |
| 616 | 100 | 1272 | 0xFF0606F4（青の隅付近） |
| 463 | 100 | 1272 | 0xFFF9EEF4（白の隅付近） |
| 500 | 44 | 1160 | 0xFFBE0141 |
| 580 | 84 | 1240 | 0xFF3F01C1 |
| 414 | 2 | 1076 | 0xFF202020（背景） |
| 665 | 125 | 1322 | 0xFF202020（背景） |

**probe：** `EpiGpuProbe2` の bit3 を A-1 とする。A-1 は bit0..2 を必要とし、実行値は Probe 0xBFFFFE80 + Probe2 **15**。許す組み合わせは Probe2 ∈ {0, 1, 3, 7, 15} だけ（0 以外は Probe 0xBFFFFE80 のときだけ）。それ以外は status 6。

**判定（Checks）：**
- bit0：V-1 成功（前段の条件すべて）。
- bit1：241 フレームすべてが順に fence され、data[25] の最終値が 0xA10000F0。idle、RPTR / WPTR / shadow 2278、エラー割り込みなし。
- bit2：最後のフレームの後で data[23] = 0xCAFE0015、data[24] = 0xCAFE0016。
- bit3：最後のフレームで、正方形の core-in が偶数行・奇数行とも 12324 画素すべて許容内。
- bit4：最後のフレームで、背景の core が両パリティとも 19484 画素すべて許容内。かつ、箱の外の band が退避値と同じ。
- bit5：復元後の band が退避値と完全に一致する。
- 期待値は **0x3F**。

**診断 `GpuGmuA1`（REG_BINARY、ABI は実装側で固定）：**
- `Cp`（G2 形式）、`VChecks`、`VReason`、`Ib[61]` の照合結果（`IbBadCount / IbFirstBad / IbBadValue`）。
- `FramesDone`（fence まで済んだフレーム数、期待値 241）、`FailFrame`、`FailData25`、`FailRptr`、`FailWptr`（止まった場合）。
- `FenceMaxUs`（1 フレームの fence 待ちの最大値）、`FenceTotalUs`、`ElapsedMs`（フレーム 0 の投入から最後の fence まで）。時間は `KeQueryInterruptTime` で測る。
- `SqGoodEven / SqGoodOdd / SqBad / SqFirst / SqValue / SqExpected`、`BgGoodEven / BgGoodOdd / BgBad / BgFirst / BgValue`、`MaxErr[3]`、`OutsideChanged / OutsideFirst / OutsideOld / OutsideNew`。
- `Sample[18]`：上の 9 標本の偶数行と奇数行の値（標本ごとに偶数、奇数の順）。
- `DataAfter[3]`（data[23..25]）、`CpInterrupt`、`CpProtect`、`CpStatus1`、`IbBaseLow / High`、`IbRemaining`、`GlobalStatus[2]`、`GlobalBefore[4]`、`GlobalAfter[4]`、`MaskBefore / After`。
- `ScanCount / ScanFirst / ScanDwords`：V-1 と同じ走査。除外に、ring packet `off < 2278×4`、`[0x5600, 0x5B80)`、data `[0x7000, 0x7068)` を加える。
- `RestoreMismatch`、`RestoreFirst`、`HoldMs`、`Checks`、`Prepared`、`BackupStatus`、`HoldStatus`、`RestoreStatus`。
- breadcrumb は 0x1B00 番台。毎フレームの breadcrumb は flush が重いので書かない。代わりに 16 フレームごとに 0x1B40 + (f/16) を書く。

**危険と対策：**
- 時間：StartDevice の中で、D-1 の 5 秒、V-1 の 5 秒、A-1 の 4〜8 秒 + 2 秒を足すと、最大で約 20 秒かかる。いままでの保持で問題は出ていないが、長すぎて PnP や dxgkrnl が待ちきれない兆候（start の失敗、bugcheck 0x9F など）が出たら、FRAMES を 120 に減らす。
- VB の書き換えは、fence を待ってから行う。待ちが上限を超えたときは書き換えず、そのまま止める。こうすれば、GPU が読んでいる途中の VB を CPU が書くことはない。
- 画面の更新は DPU の autorefresh 任せで、フレームとは同期しない。途中で絵が裂けて見える（tearing）ことがあるが、判定には影響しない。
- 書き込み先は D-1 / V-1 と同じく scissor で箱に限られる。

**生成器：** scratchpad の `tools/a1ib.py`。IB8 の dword 一覧は `a1_ib8.txt`、表は `a1_table.inc`（C の初期化子 `GmuA1Table[120][12]`、そのまま include できる）。

**この後：** T-1（texture）。A-1 が通れば、texture を貼った正方形を回すこともできる。

#### 9.21.44 v75 の結果（V-1、2026-11-14）：varying で補間した三角形が画面に出た

v75（20.0.2.75、oem133）。reboot 後、`EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2=7` で restart-device を 1 回実行した。D-0 は `E1000000 / 1080x2400 / 4320 / 22`。GpuProbeStatus 0、GpuGmuStatus 0、EpiGpuProbeStep 0xFFFF、デバイスは OK。スタックは GpuStackAtCx 0x11F60、GpuStackMin 0x11468。画面には D-1 の正方形のあと、上が赤・左下が緑・右下が青の三角形が出た（目視で確認）。

**GpuGmuV1：**
- Status 0、Reason 0、**Checks 0x3F**、DChecks 0x3F（D-1 も成功）、Prepared 1、IbBadCount 0。
- RPTR / WPTR / shadow 100 → **109**、WptrWrites 1、RBBM 1、割り込み・HW_FAULT・CP_INT・PROTECT・STATUS_1 すべて 0、IB1_BASE 0x70015100（残り 0）、MASK 0 / 0 / 0。global fault は前後とも 0。CB の FSR 0x400 / FAR は S-1 以来の古い値で、増えていない。
- data[20..22] = CAFE0012 / CAFE0013 / CAFE0014。
- core-in：偶数行 15500、奇数行 15500、不一致 0。**MaxErr は B / G / R とも 0**（許容 ±2 を使わず、整数の期待値と完全に一致）。
- 標本 6 点は、偶数行・奇数行とも期待値どおり：FF555556、FFF20607、FF07F305、FF0704F4、FF077C7D、FF37A325。
- edge 画素 3536 のうち、変化 1768、不変 1768（情報のみ）。箱の外と core-out の変化 0。
- ring 走査 6551 dw で該当 0。保持 5000 ms、復元の不一致 0、Backup / Hold / Restore の Status はすべて 0。

**分かったこと：**
- TRILIST、VPC の varying 配置（var0 を loc 0..3、位置を loc 4..7）、`bary.f` による重心補間、FS 出力 r1 が、どれも仕様どおりに動いた。
- GPU の補間と UNORM 変換の結果は、整数で計算した `(510·w + AREA) / (2·AREA)` と全画素で一致した（丸めは最近接）。
- restart-device はすぐに戻る。probe は start の中で続くので、EpiDiag は EpiGpuProbeStep が 0xFFFF になってから読む。

**次：** A-1（§9.21.43、回る四角）。


#### 9.21.45 A-1 の実装（実機未実行）

§9.21.43 を実装した。実行値は `EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2=15`。Probe2 は 0 / 1 / 3 / 7 / 15 だけを許し、0以外は Probe が上記と完全一致する必要がある。A-1 は R-1 / D-1 / V-1 を必須とし、V-1 の成功・復元確認後、同じ OOB の中で続ける。

前段の Status / Reason / Checks / WPTR / data に加えて、RPTR / WPTR / shadow 109、既存の ring / IB / shader / 頂点 / data、MASK 0、外部 band と D-0 の情報を再確認する。ring[109..2277] もすべて0を求める。前段未成功は Reason 8、状態不一致は12、MASK 不一致は15で未投入となる。CPU map と退避は V-1 の復元後に改めて行う。SMMU の追加 region はない。

IB8（61 dw / 18 packet）、VB A/B（96 dwずつ）、data[23..25] を準備・照合する。頂点は最初だけ背景を含めて全体を書き、フレーム1以降は dw48..95 の正方形だけを更新する。`epi_gmu_a1_table.inc` の120段の座標表を整数の bit 列として読む。頂点の生成・更新と期待色の計算に、カーネルでの浮動小数演算はない。IB8 の先頭は CACHE_INVALIDATE と WFI で、毎フレームの VB を読み直す。

フレーム0..240を逐次投入し、ring の9語とバリアの後に WPTR を更新する。次の頂点を書けるのは、そのフレーム固有の data[25]、native RPTR、WPTR、shadow がそろった後だけ。MASK、GX の状態、エラー割り込みも待ちの間に確認する。AHB fenced write は従来の2 ms・再送規則を使い、投入からフレーム完了までの合計に100 msの上限を設ける。最後のフレームでは RBBM / CX_BUSY の idle もこの上限内で確認する。待ちが失敗したら、その後の VB 更新・packet 投入は行わない。

各フレームの完了後に16 ms待つ。最終 WPTR は2278で、静的な上限検査により4096未満を保証する。最後は表の index 0 に戻り、画素を判定した後に2秒保持してから全域を復元・照合する。フレーム待ちや後続の診断が失敗した場合は2秒保持を省略して復元に進む。途中失敗時も退避済みなら復元し、CPU map と退避プールを解放する。診断 trace は既存の GMU_BOOT_TRACES プールに置き、cleanup / keep の両方で保存する。

最終の期待色は2つの三角形の辺関数を展開した整数式を使う。2倍座標の `u=2*column+1-920`、`t=2*view+1-48` に対し、面積51200の R/G/B 重みは `51200-160*u`、`abs(160*u-320*t)`、`320*t`。仕様の3隅の色の重み付き和と同じで、対角線上でも一致する。core の分類と許容誤差は仕様どおり。背景は FF202020、箱の外は退避値との完全一致を求める。

`GpuGmuA1` は **REG_BINARY、464 B（116 DWORD）**。順序は以下。Status は NTSTATUS、ほかは ULONG。IB8 の61語自体は重複して保存せず、照合結果3項目を保存する。

```text
Cp (140 B、G2 形式), VChecks, VReason, IbBadCount, IbFirstBad, IbBadValue
FramesDone, FailFrame, FailData25, FailRptr, FailWptr, FenceMaxUs, FenceTotalUs, ElapsedMs
SqGoodEven, SqGoodOdd, SqBad, SqFirst, SqValue, SqExpected
BgGoodEven, BgGoodOdd, BgBad, BgFirst, BgValue, MaxErr[3]
OutsideChanged, OutsideFirst, OutsideOld, OutsideNew, Sample[18], DataAfter[3]
CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining
GlobalStatus[2], GlobalBefore[4], GlobalAfter[4], MaskBefore, MaskAfter, ScanCount, ScanFirst, ScanDwords
RestoreMismatch, RestoreFirst, HoldMs, Checks, Prepared, BackupStatus, HoldStatus, RestoreStatus
```

Checks は仕様の6ビットで期待値3F。FramesDone は fence まで済んだ数で241が目標。FailFrame はフレームループが止まった場合だけ設定する。FailRptr / Wptr はその時点で安全に読めた最後の値で、GX 確認などが先に失敗した場合は直前のフレームの値が残る。時間は KeQueryInterruptTime で測り、FenceMaxUs / TotalUs は WPTR 投入から固有 fence と native / shadow RPTR 確認まで（AHB 再送も含む）。ElapsedMs はフレーム0投入から最後の fence までで、最後の16 ms待機と2秒保持は含まない。

MaxErr は B/G/R 順で正方形と背景の core 全体の最大誤差。Sample は仕様の9標本ごとに偶数行・奇数行の順。SqFirst / BgFirst / OutsideFirst / RestoreFirst は band 内バイト位置、IbFirstBad は IB 内 DWORD 位置、ScanFirst は ring 内バイト位置。走査は仕様の範囲を除く4027 DWORD。未記録・該当なしは FFFFFFFF、未実行 Status は NOT_FOUND。FramesDone / FenceMaxUs / FenceTotalUs / HoldMs / Checks / Prepared は0で初期化する。

Reason は従来の番号に、**16 = フレーム完了の100 ms時間切れ**、**17 = フレーム間待機の失敗**を追加した。AHB fence の2 ms時間切れは10のまま。最初の失敗は後続の診断・復元失敗で上書きしない。

| breadcrumb | 内容 |
|---|---|
| 0x1B00 / 0x1B01 | CP診断用2ページ map / 前段・未使用 ring・MASK |
| 0x1B02 / 0x1B08 / 0x1B03 | 元の global fault / CPU map・退避 / IB8・頂点・data の準備と照合 |
| 0x1B40〜0x1B4F | f=0,16,...,240 の進行記録。個々の fence 待ち中は registry を書かない |
| 0x1B10〜0x1B1B / 0x1B20 | 従来と同じ CP 診断12項目 / 後の global fault |
| 0x1B30 / 0x1B31 / 0x1B32 | 保持前の診断保存・flushと2秒待機 / 必須復元 / 復元後の全域照合 |

IB8 の61語は文書の表と提示された a1_ib8.txt と一致することを静的に確認した。120段の回転表、header parity、18 packet / 14 register と CP_PROTECT 範囲外、最終 core の画素数・標本9点、464 B の ABI、4027語の走査、ring の上限も確認した。shim には時間を進める時計、逐次 fence と遅延・時間切れ・エラー注入、頂点更新の記録、最終画像の独立した外積による peer を追加した。peer は shader ISA や回転中の全画像を実行するものではない。

試験ケースは241フレームの順序・全頂点・最終標本、待ち時間の集計、背景／正方形／箱外の破壊、途中停止後に VB と ring を進めないこと、100 ms時間切れ、誤った fence 値、エラー割り込み、前段・空き ring・MASK・map・退避・IB照合の失敗、粗い進行記録とその保存失敗、最初の Reason、AHB 再送、診断保存・復元失敗、旧モード、KeepCx を含む。ドライバ／ホスト試験のビルド・実行、版番号変更、署名、配置、実機実行、コミットは行っていない。

#### 9.21.46 v76 の結果（A-1、2026-11-14）：回る四角が画面に出た

v76（20.0.2.76、oem134）。reboot 後、`EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2=15` で restart-device を 1 回実行した。D-0 は `E1000000 / 1080x2400 / 4320 / 22`。GpuProbeStatus 0、EpiGpuProbeStep 0xFFFF、デバイスは OK。スタックは GpuStackAtCx 0x11F60、GpuStackMin 0x11448。画面には D-1、V-1 のあと、暗い灰色の箱の中で 4 隅が赤・緑・青・白の正方形が回った（目視で確認）。机上試験の修正は `gmu_test.cxx` のループ変数名だけ（C4456）。

**GpuGmuA1：**
- Status 0、Reason 0、**Checks 0x3F**、VChecks 0x3F（V-1 も成功）、Prepared 1、IbBadCount 0。
- **FramesDone 241**、FailFrame なし。WptrWrites 0xF1（241）。RPTR / WPTR / shadow 109 → **2278**。RBBM 1、CX_BUSY bit23 0、割り込み・HW_FAULT・CP_INT・PROTECT・STATUS_1 すべて 0。IB1_BASE 0x70015600（残り 0）、MASK 0 / 0。global fault は前後とも 0。CB の FSR 0x400 / FAR / FSYNR は V-1 と同じ古い値で、新しい fault はない。
- data[23..25] = CAFE0015 / CAFE0016 / **A10000F0**。
- 最後のフレーム：正方形の core-in は偶数行・奇数行とも 12324、背景の core は両方とも 19484、不一致 0。**MaxErr は B / G / R とも 0**（整数の期待値と完全に一致）。箱の外の変化 0。
- 標本 9 点は、偶数行・奇数行とも期待値どおり：FF7F0181、FFF9060B、FF06EE0B、FF0606F4、FFF9EEF4、FFBE0141、FF3F01C1、FF202020、FF202020。
- ring 走査 4027 dw で該当 0。保持 2000 ms、復元の不一致 0、Backup / Hold / Restore の Status はすべて 0。

**時間：**
- ElapsedMs 7546（241 フレームで 1 フレーム約 31.3 ms）。16 ms の `KeDelayExecutionThread` は、既定の timer 分解能（約 15.6 ms）で 2 tick に切り上がっている。
- FenceMaxUs / FenceTotalUs は 0、Cp.Polls 1。`KeQueryInterruptTime` は clock tick ごとにしか進まないので、どのフレームも投入から fence まで 1 tick 未満で終わった、という意味になる（実際の GPU 時間はこの方法では測れない）。

**分かったこと：**
- ring の連続使用（折り返しなし、dword 109..2277）、毎フレームの WPTR 更新、フレームごとの CACHE_FLUSH_TS による fence、fence 後の CPU による VB 書き換えが、241 回とも順に動いた。
- IB8 先頭の CACHE_INVALIDATE で、CPU が書き換えた頂点が毎フレーム読み直されている（最後のフレームの絵が角度 0 の期待値と一致した）。
- StartDevice の中で D-1・V-1・A-1 を続けて約 20 秒かかったが、start の失敗や bugcheck は出なかった。

**次：** T-1（texture）。より細かい時間を測るなら、`KeQueryPerformanceCounter` を使う。

#### 9.21.47 T-1 の提案：texture を貼った正方形を画面に描く（文章仕様、未実装）

A-1 の後に、8×8 texel の texture を最近傍（NEAREST）で sample して、A-1 の角度 0 と同じ位置に正方形を描く。初めて TP（texture 処理部）を使う段階で、次の 4 つを確かめる。

- texture 記述子（TEX_CONST）と sampler（TEX_SAMP）を `CP_LOAD_STATE6_FRAG` で読ませる。
- FS の texture prefetch（`SP_FS_PREFETCH_CMD`）で sample する。
- 線形の texture 配置（pitch を含む）を正しく読む。
- 8 bit UNORM の値を、そのまま書き戻す。

表示は D-1 / V-1 / A-1 と同じ band と 2 パス方式で行う。

**手本：** Turnip の blit 経路（`tu_clear_blit.cc` の `r3d_src_common` / `r3d_src_buffer` と `build_blit_fs_shader`）。

- blit の FS は「varying VAR0 の 2 成分で texture を 1 回 sample して、そのまま出力する」だけである。ir3 はこれを texture prefetch にして、shader 本体は `(sy)end` だけになる。
- sampler は NEAREST、CLAMP_TO_EDGE、`UNNORM_COORDS`（座標を texel 単位で渡す）で、word0 に blob と同じ 0x60000 を足す。
- 記述子と sampler は `SS6_INDIRECT` で読ませ、同じアドレスを `SP_FS_TEX_SAMP` / `SP_FS_TEX_CONST` にも書く。`SP_FS_TEX_COUNT` は 1。
- T-1 はこの組み合わせを、そのまま固定値で書く。

**前提の事実：**
- 状態は V-1 の IB7 が設定したものを引き継ぐ。A-1 の IB8 は CACHE_INVALIDATE と pass ごとの register しか書いていない。
  - VFD 2 属性（attr1 = r1.xyzw）、VPC の var0 を loc 0..3、HLSQ_CONTROL_3 の IJ_PERSP_PIXEL = r0.x、GRAS_CNTL / RB_RENDER_CONTROL0 の IJ、`SP_FS_OUTPUT_REG[0]` = r1.x、TRILIST をそのまま使う。
  - V-1 では var0 に色 (B, G, R, 1) を入れていた。T-1 では同じ場所に texel 座標 (s, t, 0, 1) を入れる。
- prefetch は var0 の 2 成分（loc 0, 1）を IJ r0.x で補間し、sample の結果を r1.xyzw に書いてから shader を始める。Turnip は「prefetch があるとき IJ_PERSP_PIXEL は r0.x でなければならない」としていて、V-1 の配置はこれを満たす。
- 枠バッファの書き方は、MRT の x 成分がメモリの byte 0 に入る（V-1 で確認済み。x に B を入れると画面の青になる）。texture も FMT6_8_8_8_8_UNORM / WZYX で byte 0 を x として読む。したがって、**texel の dword がそのまま画素の dword になる**。UNORM8 → float → UNORM8 の往復は誤差なしなので、期待値は texel の値そのもの（許容 0）である。
- ring は A-1 の後で WPTR 2278。T-1 の packet は 9 dw で、dword 2278..2286 を使い、WPTR は **2287** で終わる。折り返さない。

**絵：**
- 正方形は A-1 の角度 0 と同じで、view 座標で (460, 24)〜(620, 104)、実際の画素で列 460..619、行 1120..1279（v 24..103）。背景は描かない。箱の残りは、A-1 の復元後の内容がそのまま残る。
- 三角形 2 枚 (0,1,2)、(0,2,3)。1 回の draw は 6 頂点。隅 0..3 は左上・右上・右下・左下で、texel 座標は (0,0)、(8,0)、(8,8)、(0,8)。`UNNORM_COORDS` なので、s / t は 0..8 の texel 単位になる。
- 1 texel は、横 20 列 × 縦 10 view 行（実際は 20 行）になる。画素中心と texel 境界の距離は最小でも s 方向 0.025 texel、t 方向 0.05 texel である。補間と TP の座標精度（1/256 texel 程度）に比べて十分大きく、最近傍の結果は一意に決まる。
- texel (i, j)（i が列、j が行、j = 0 が上）の値は `0xFF000000 | (32i+16)<<16 | (32j+16)<<8 | ((i+j)&1 ? 0xC0 : 0x40)` とする。R が列、G が行、B が市松模様になる。64 texel はすべて違う値で、左右・上下の反転や転置は値から分かる。
- texture の 1 行は 64 B で、8 texel（32 B）の後の 8 dword を詰め物 `0xFFFF00FF` で埋める。pitch を 32 B と誤って読むと、詰め物の色（R = FF）が出るので見分けられる。

**配置**（どれも ring の中で、A-1 までの走査で 0 であることを確認している範囲）：

| 項目 | 場所 | 内容 |
|---|---|---|
| IB9 | 0x70016400（107 dw、32 packet） | 下表 |
| FS4 | 0x70016880（32 dw = 128 B） | `00000000 13000000`（`(sy)end`）。残り 30 dw は 0（nop） |
| VB C | 0x70016900（48 dw = 6 頂点 × 32 B） | パス A |
| VB D | 0x700169C0（48 dw） | VB C の x を +8 したもの |
| TEX_CONST | 0x70016A80（16 dw、64 B 境界） | `0C006880 00040008 20002000 0 70016C00 0` と、残り 10 dw は 0 |
| TEX_SAMP | 0x70016AC0（4 dw、16 B 境界） | `00060920 00000060 0 0` |
| 境界色表 | 0x70016B00（128 B、128 B 境界） | すべて 0。CLAMP_TO_EDGE では使わないが、`SP_TP_BORDER_COLOR_BASE_ADDR` / `SP_PS_TP_BORDER_COLOR_BASE_ADDR` に未 map のアドレスを残さないために置く |
| texture | 0x70016C00（512 B = 8 行 × 64 B） | 上の texel と詰め物 |
| data[26..27] | 0x70017068 / 6C | パス A / B の PC_CCU_FLUSH_COLOR_TS：0xCAFE0017 / 0xCAFE0018 |
| data[28] | 0x70017070 | ring の CACHE_FLUSH_TS：0xCAFE0019 |

- VB の 1 頂点は `x, v, 0, 1.0, s, t, 0, 1.0`。パス A の 6 頂点は、隅 0,1,2,0,2,3 の順に次の値を並べる。
  - 隅 0：`43E60000 41C00000 0 3F800000 0 0 0 3F800000`
  - 隅 1：`441B0000 41C00000 0 3F800000 41000000 0 0 3F800000`
  - 隅 2：`441B0000 42D00000 0 3F800000 41000000 41000000 0 3F800000`
  - 隅 3：`43E60000 42D00000 0 3F800000 0 41000000 0 3F800000`
- パス B は x だけ +8 する（460 → 468 は `43EA0000`、620 → 628 は `441D0000`）。

**記述子の中身：**
- **TEX_CONST word0：** `0x0C006880`。内訳は FMT 0x30（FMT6_8_8_8_8_UNORM）、SWAP WZYX、SWIZ X/Y/Z/W、TILE6_LINEAR、MIPLVLS 0。
- **TEX_CONST word1〜5：**
  - word1 `0x00040008`：WIDTH 8、HEIGHT 8。
  - word2 `0x20002000`：PITCH 64 B、TYPE A6XX_TEX_2D、PITCHALIGN 0。
  - word3 は 0。
  - word4 / 5 は BASE 0x70016C00 / 0。
- **TEX_SAMP：**
  - word0 `0x00060920`：XY_MAG / XY_MIN は NEAREST、WRAP_S/T/R は CLAMP_TO_EDGE、0x60000 は blob と同じ値。
  - word1 `0x60`：UNNORM_COORDS、MIPFILTER_LINEAR_FAR。
- **`SP_FS_PREFETCH_CMD[0]`：** `0x23C40000`（A6XX の bit 配置）。内訳は SRC = inloc 0、SAMP_ID 0、TEX_ID 0、DST = r1.x（regid 4）、WRMASK 0xF、HALF 0、BINDLESS 0、CMD = TEX_PREFETCH_SAM（1）。
- **`SP_FS_PREFETCH_CNTL`：** 1（COUNT 1。IJ_WRITE_DISABLE は立てない）。
- **`SP_FS_CONFIG`：** `0x20300`（ENABLED、NTEX 1、NSAMP 1）。INSTRLEN は 1。
- **`SP_FS_CTRL_REG0`：** `0x85400100`。V-1 の 0x81400100 に PIXLODENABLE（bit26）を足す。Turnip は、暗黙の LOD を使う sample のとき `need_pixlod` でこの bit を立てる。T-1 は mip が 1 段なので LOD は結果に影響しないが、手本に合わせる。
- **`CP_LOAD_STATE6_FRAG`：** sampler は `0x00520000`（ST6_SHADER、SS6_INDIRECT、SB6_FS_TEX、1 unit）、texture は `0x00524000`（ST6_CONSTANTS）。FS 本体の `0x00720000` と同じ並びで、STATE_BLOCK を 0xC から 0x4 に変えたものである。

**IB9：**

| # | 群 | dw | packet | header | 値 | 内容 |
|---|---|---|---|---|---|---|
| 1 | S | 0 | pkt7 0x46 ×1 | 0x70460001 | 0x31 | CP_EVENT_WRITE CACHE_INVALIDATE (texture, descriptors and VB were written by the CPU) |
| 2 | S | 2 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 3 | S | 3 | pkt4 0xBB08 ×1 | 0x40BB0801 | 0xBF | HLSQ_INVALIDATE_CMD |
| 4 | S | 5 | pkt4 0xAB04 ×2 | 0x48AB0402 | 0x20300、1 | SP_FS_CONFIG (ENABLED, NTEX=1, NSAMP=1), SP_FS_INSTRLEN=1 |
| 5 | S | 8 | pkt4 0xA980 ×1 | 0x40A98001 | 0x85400100 | SP_FS_CTRL_REG0 (V-1 value + PIXLODENABLE) |
| 6 | S | 10 | pkt4 0xA982 ×7 | 0x48A98207 | 0、0x70016880、0、0、0、0、0 | SP_FS_OBJ_FIRST_EXEC_OFFSET, OBJ_START lo/hi, PVT_MEM_* |
| 7 | S | 18 | pkt7 0x34 ×3 | 0x70348003 | 0x720000、0x70016880、0 | CP_LOAD_STATE6_FRAG (SB6_FS_SHADER, 1 unit, FS4) |
| 8 | S | 22 | pkt4 0xB302 ×2 | 0x48B30202 | 0x70016B00、0 | SP_TP_BORDER_COLOR_BASE_ADDR (zeroed 128 B; never used by CLAMP_TO_EDGE) |
| 9 | S | 25 | pkt4 0xB180 ×2 | 0x40B18002 | 0x70016B00、0 | SP_PS_TP_BORDER_COLOR_BASE_ADDR |
| 10 | S | 28 | pkt7 0x34 ×3 | 0x70348003 | 0x520000、0x70016AC0、0 | CP_LOAD_STATE6_FRAG (ST6_SHADER = sampler, SS6_INDIRECT, SB6_FS_TEX, 1 unit) |
| 11 | S | 32 | pkt4 0xA9E0 ×2 | 0x40A9E002 | 0x70016AC0、0 | SP_FS_TEX_SAMP lo/hi |
| 12 | S | 35 | pkt7 0x34 ×3 | 0x70348003 | 0x524000、0x70016A80、0 | CP_LOAD_STATE6_FRAG (ST6_CONSTANTS = texture, SS6_INDIRECT, SB6_FS_TEX, 1 unit) |
| 13 | S | 39 | pkt4 0xA9E4 ×2 | 0x48A9E402 | 0x70016A80、0 | SP_FS_TEX_CONST lo/hi |
| 14 | S | 42 | pkt4 0xA9A7 ×1 | 0x40A9A701 | 1 | SP_FS_TEX_COUNT |
| 15 | S | 44 | pkt4 0xA99E ×2 | 0x40A99E02 | 1、0x23C40000 | SP_FS_PREFETCH_CNTL (COUNT=1, IJ write enabled), SP_FS_PREFETCH_CMD[0] |
| 16 | S | 47 | pkt4 0xA9A3 ×1 | 0x48A9A301 | 0 | SP_FS_BINDLESS_PREFETCH_CMD[0] |
| 17 | A | 49 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x19C、0x7F029B | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 18 | A | 52 | pkt4 0x840A ×2 | 0x48840A02 | 0x19C、0x7F029B | GRAS_2D_RESOLVE_CNTL_1/2 |
| 19 | A | 55 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x19C、0x7F029B | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 20 | A | 58 | pkt4 0xA010 ×4 | 0x40A01004 | 0x70016900、0、0xC0、0x20 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 21 | A | 63 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71008A00、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 22 | A | 68 | pkt7 0x38 ×3 | 0x70388003 | 0x84、1、6 | CP_DRAW_INDX_OFFSET (TRILIST, AUTO_INDEX, 1 instance, 6 vertices) |
| 23 | A | 72 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x70017068、0、0xCAFE0017 | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[26] |
| 24 | A | 77 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 25 | B | 78 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x1A4、0x7F02A3 | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 26 | B | 81 | pkt4 0x840A ×2 | 0x48840A02 | 0x1A4、0x7F02A3 | GRAS_2D_RESOLVE_CNTL_1/2 |
| 27 | B | 84 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x1A4、0x7F02A3 | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 28 | B | 87 | pkt4 0xA010 ×4 | 0x40A01004 | 0x700169C0、0、0xC0、0x20 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 29 | B | 92 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71009AC0、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 30 | B | 97 | pkt7 0x38 ×3 | 0x70388003 | 0x84、1、6 | CP_DRAW_INDX_OFFSET (TRILIST, AUTO_INDEX, 1 instance, 6 vertices) |
| 31 | B | 101 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x7001706C、0、0xCAFE0018 | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[27] |
| 32 | B | 106 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |

- 32 packet の register はすべて、`prot.py` で CP_PROTECT の範囲外であることを確認した。
- ring packet は `70BF8003 70016400 00000000 0000006B 70460004 00000004 70017070 00000000 CAFE0019`。

**手順（A-1 の復元の後、OOB 解除前）：**
1. 前段：次がすべて成り立つことを確かめる。不成立なら Reason 8 / 12 / 15 で未投入とする。
   - A-1 の Status が成功、Reason 0、Checks 0x3F、FramesDone 241。
   - WPTR / RPTR / shadow 2278、data[23..25] = CAFE0015 / CAFE0016 / A10000F0、MASK 0。
   - ring[0..2277] と既存の IB / シェーダ / 頂点 / data[0..25] が照合で一致する。
   - **ring[2278..2286] と T-1 の置き場所（0x6400..0x6800、0x6880..0x6E00）がすべて 0**。
2. band の map と退避は A-1 と同じ。A-1 の復元後の band を改めて退避する。
3. 準備：IB9、FS4、VB C/D、TEX_CONST、TEX_SAMP、境界色表、texture を書く。data[26..28] は 0xFFFFFFFF にする。どれも読み返して照合する。
4. バリアを置き、ring[2278..2286] に packet を書き、もう一度バリアを置いて、WPTR = 2287 を書く。
5. data[28] == 0xCAFE0019 かつ RPTR == WPTR == shadow == 2287、RBBM / CX_BUSY が idle になるまで待つ。上限は A-1 の 1 フレームと同じ 100 ms。
6. 判定して、**5 秒保持**してから復元する。保持中の画面には、市松模様のグラデーションの正方形が出る。左上が暗い青緑、右へ行くほど赤、下へ行くほど緑が強くなる。
7. 復元と照合は D-1 と同じ。途中で止まった場合も、band を map できていれば必ず復元する。

**期待画像（整数だけで計算）：**
- 各パリティ（偶数行・奇数行）を次の 2 つに分ける。辺の上に来る画素はない。正方形の辺は整数座標で、画素中心は .5 なので、どちらかに必ず入る。
  - **正方形：** `460 ≤ 列 ≤ 619` かつ `24 ≤ v ≤ 103` の **12800** 画素。期待値は `texel((列−460)/20, (v−24)/10)`（整数除算）で、許容 **0**（完全一致）。
  - **箱の残り：** 箱（列 412..667、v 0..127）のうち正方形の外の **19968** 画素。退避値と同じであること。
- 箱の外の band も、退避値と同じであること。
- 標本（偶数行・奇数行の両方を読む）：

| 列 | v | 行 | texel | 期待値 |
|---|---|---|---|---|
| 470 | 29 | 1130 | (0,0) | 0xFF101040 |
| 610 | 29 | 1130 | (7,0) | 0xFFF010C0 |
| 610 | 99 | 1270 | (7,7) | 0xFFF0F040 |
| 470 | 99 | 1270 | (0,7) | 0xFF10F0C0 |
| 530 | 59 | 1190 | (3,3) | 0xFF707040 |
| 550 | 74 | 1220 | (4,5) | 0xFF90B0C0 |
| 479 | 33 | 1138 | (0,0) | 0xFF101040（texel 境界の直前） |
| 480 | 34 | 1140 | (1,1) | 0xFF303040（texel 境界の直後） |
| 414 | 2 | 1076 | — | 退避値（箱の中、正方形の外） |
| 665 | 125 | 1322 | — | 退避値 |

**probe：** `EpiGpuProbe2` の bit4 を T-1 とする。T-1 は bit0..3 を必要とし、実行値は Probe 0xBFFFFE80 + Probe2 **31**。許す組み合わせは Probe2 ∈ {0, 1, 3, 7, 15, 31} だけ（0 以外は Probe 0xBFFFFE80 のときだけ）。それ以外は status 6。

**判定（Checks）：**
- bit0：A-1 成功（前段の条件すべて）。
- bit1：data[28] = 0xCAFE0019、idle、RPTR / WPTR / shadow 2287、エラー割り込みなし、IB1 の残り 0。
- bit2：data[26] = 0xCAFE0017、data[27] = 0xCAFE0018。
- bit3：正方形が偶数行・奇数行とも 12800 画素すべて期待値と完全に一致する。
- bit4：箱の残りが両パリティとも 19968 画素すべて退避値と同じで、かつ箱の外の band も退避値と同じ。
- bit5：復元後の band が退避値と完全に一致する。
- 期待値は **0x3F**。

**診断 `GpuGmuT1`（REG_BINARY、ABI は実装側で固定）：**
- `Cp`（G2 形式）、`AChecks`、`AReason`。
- 照合結果：`IbBadCount / IbFirstBad / IbBadValue`、`DescBad`（TEX_CONST / TEX_SAMP / FS4 / VB / texture の読み返しの不一致数）。
- 正方形：`SqGoodEven / SqGoodOdd / SqBad / SqFirst / SqValue / SqExpected`、`MaxErr[3]`。
- `TexelBad[2]`：64 texel ごとの不一致の bit 表（bit = j*8+i）。
- `SqZero`：値が 0x00000000 / 0xFF000000 だった画素の数。prefetch が何も書かない場合の目印にする。
- `SqPad`：値が詰め物 0xFFFF00FF だった画素の数。pitch の誤りの目印にする。
- 箱の残りと箱の外：`BoxGoodEven / BoxGoodOdd / BoxBad / BoxFirst / BoxValue / BoxOld`、`OutsideChanged / OutsideFirst / OutsideOld / OutsideNew`。
- `Sample[20]`：上の 10 標本の偶数行と奇数行の値（標本ごとに偶数、奇数の順）。
- レジスタと状態：`DataAfter[3]`（data[26..28]）、`CpInterrupt`、`CpProtect`、`CpStatus1`、`IbBaseLow / High`、`IbRemaining`、`GlobalStatus[2]`、`GlobalBefore[4]`、`GlobalAfter[4]`、`MaskBefore / After`、`FenceUs`。
- `ScanCount / ScanFirst / ScanDwords`：A-1 と同じ走査。除外に、ring packet `off < 2287×4`、`[0x6400, 0x6800)`、`[0x6880, 0x6E00)`、data `[0x7000, 0x7074)` を加える。
- 後始末：`RestoreMismatch`、`RestoreFirst`、`HoldMs`、`Checks`、`Prepared`、`BackupStatus`、`HoldStatus`、`RestoreStatus`。
- breadcrumb は 0x1C00 番台。

**失敗したときの見分け方と次の手：**
- **SMMU fault が出て、FAR が T-1 の範囲外の場合：** TP がどこを読みに行ったかを FAR で見る。境界色表のアドレスなら、境界色表の大きさや置き場所を見直す。
- **正方形が全部 0 / 0xFF000000（SqZero）の場合：** prefetch が動いていない。
  - 第 1 案：`SP_FS_CTRL_REG0` の PIXLODENABLE を外す。
  - 第 2 案：FS を `bary.f` 2 回 + cat5 `sam` + `(sy)end` にした T-1b に切り替える（cat5 の encoding は ir3-cat5.xml で別に確かめる）。
- **一部の texel だけ違う、または値が転置・反転している場合：** TexelBad と SqValue から、座標の割り当て（s / t、j の向き）を直す。
- **SqPad が出る場合：** PITCH の単位を見直す。
- **色の順が入れ替わっている（R と B など）場合：** TEX_CONST の SWAP / SWIZ を直す。

**危険と対策：**
- 時間：StartDevice の中で、D-1 の 5 秒、V-1 の 5 秒、A-1 の約 10 秒に、T-1 の 5 秒が加わり、約 25 秒になる。start の失敗や bugcheck 0x9F の兆候が出たら、T-1 の保持を 2 秒にするか、A-1 の FRAMES を減らす。
- TP が読むのは、ring の中の T-1 の領域（記述子、sampler、境界色表、texture）だけである。どれも既存の SMMU map の中にある。追加の region はない。
- 書き込み先は、これまでと同じく scissor で箱に限られる。

**生成器：** scratchpad の `tools/t1ib.py`。IB9 の dword 一覧は `t1_ib9.txt` にある。VB / TEX_CONST / TEX_SAMP / texture の値も、同じ生成器が出力する。

**この後：** T-1 が通れば、A-1 の回転と組み合わせて、texture を貼った正方形を回せる。その後は、GMEM（tile 描画）か、ring の折り返しと IB の ring 外への移動に進む。


#### 9.21.48 T-1 の実装（実機未実行）

§9.21.47 を実装した。実行値は `EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2=31`。Probe2 は 0 / 1 / 3 / 7 / 15 / 31 だけを許し、0以外は Probe が上記と完全一致する必要がある。T-1 は A-1 までの全段を必須とし、同じ OOB の中、A-1 の復元後に実行する。

A-1 の成功、Reason 0、Checks 3F、FramesDone 241、WPTR 2278、data[23..25] と復元成功を確認する。さらに native RPTR / WPTR / shadow 2278、MASK 0、既存 ring / IB / shader / 頂点 / data、D-0 と外部 band の情報を照合する。ring[2278..2286] と 6400..6800 / 6880..6E00 の未使用領域は全語0を要求する。親の失敗は Reason 8、状態不一致は12、MASK 不一致は15で未投入になる。

band を改めて CPU map・退避し、IB9、FS4、VB C/D、TEX_CONST、TEX_SAMP、ゼロの境界色表128 B、texture と詰め物、data[26..28]、ring packet を準備する。すべて読み返して照合し、IB の不一致は専用3項目、FS / VB / descriptor / sampler / 境界色表 / texture の不一致は DescBad に語数を記録する。どれかが違えば投入しない。領域は既存 ring 内だけで、SMMU の追加 region はない。

WPTR=2287 を投入し、従来の AHB fenced write 再送と、その投入から合計100 msの完了待ちを行う。固有の data[28]、native RPTR / WPTR / shadow、RBBM / CX_BUSY の idle、IB1 残り0を要求し、GX・MASK・エラー割り込みも待ちの間に確認する。Reason 16 は100 ms時間切れ、10はAHBの2 ms時間切れである。FenceUs は KeQueryInterruptTime で測り、AHB 再送も含む。

判定は整数だけで、正方形内を64 texelの期待値と完全一致で比べる。許容誤差は0で、MaxErr は診断にだけ使う。箱の残りと箱の外は退避値との完全一致を要求する。完了後に5秒保持し、全域を復元・照合する。待ちや後続の診断に失敗した場合は保持を省略して復元へ進む。退避済みなら breadcrumb / GX 確認の失敗時も復元と CPU unmap を省略しない。trace は GMU_BOOT_TRACES のプールメンバとしてポインタで初期化し、cleanup / keep の両方で保存する。

`GpuGmuT1` は **REG_BINARY、468 B（117 DWORD）**。Status は NTSTATUS、ほかは ULONG。順序は以下。

```text
Cp (140 B、G2 形式), AChecks, AReason, IbBadCount, IbFirstBad, IbBadValue, DescBad
SqGoodEven, SqGoodOdd, SqBad, SqFirst, SqValue, SqExpected, MaxErr[3], TexelBad[2], SqZero, SqPad
BoxGoodEven, BoxGoodOdd, BoxBad, BoxFirst, BoxValue, BoxOld
OutsideChanged, OutsideFirst, OutsideOld, OutsideNew, Sample[20], DataAfter[3]
CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining
GlobalStatus[2], GlobalBefore[4], GlobalAfter[4], MaskBefore, MaskAfter, FenceUs
ScanCount, ScanFirst, ScanDwords, RestoreMismatch, RestoreFirst, HoldMs, Checks, Prepared
BackupStatus, HoldStatus, RestoreStatus
```

Checks は仕様の6ビットで期待値3F。SqGoodEven / Odd は各12800、BoxGoodEven / Odd は各19968が目標。MaxErr は B/G/R 順で、±1のずれでも SqBad に数える。TexelBad は bit=j*8+i、低い32 bitと高い32 bitの2語。SqZero は0またはFF000000、SqPad はFFFF00FFだった正方形内の画素数。Sample は仕様の10標本ごとに偶数行、奇数行の順。最後の2標本の期待値は退避値であり、BoxGood によって変化がないことを確かめる。

SqFirst / BoxFirst / OutsideFirst / RestoreFirst は band 内バイト位置、IbFirstBad は IB 内 DWORD 位置、ScanFirst は ring 内バイト位置。走査は仕様の範囲を除く **3407 DWORD**。未記録・該当なしは FFFFFFFF、未実行 Status は NOT_FOUND、HoldMs / Checks / Prepared は0で始める。IB9やtextureの全内容は trace に重複保存しない。

| breadcrumb | 内容 |
|---|---|
| 0x1C00 / 0x1C01 | CP診断用2ページ map / 前段・空き領域・MASK |
| 0x1C02 / 0x1C08 / 0x1C03 | 元の global fault / CPU map・退避 / 準備と全読み返し照合 |
| 0x1C04 | MASK再確認、WPTR=2287、AHB fence と100 ms上限の完了待ち（待ち中の registry 書き込みなし） |
| 0x1C10〜0x1C1B / 0x1C20 | 従来と同じCP診断12項目 / 後の global fault |
| 0x1C30 / 0x1C31 / 0x1C32 | 保持前の診断保存・flushと5秒待機 / 必須復元 / 復元後の全域照合 |

IB9 の107語は文書の表から組み立て、提示された t1_ib9.txt と一致することを静的に確認した。32 packet / 37 register と CP_PROTECT 範囲外、header parity、descriptor / prefetch の bit 値、64個の異なるtexel、各texelの200画素／パリティ、正方形12800と箱の残り19968、標本8点の色、468 B の ABI、3407語の走査も確認した。

shim は用意したtextureを読む NEAREST の peer と、ゼロ／黒／詰め物／転置／反転／texel単位の誤り、待ちの遅延・時間切れを追加した。peer は TP や shader ISA を実行するものではない。試験ケースには成功、誤差±0、TexelBadの下位／上位語、DescBad、境界色表の読み返し、未使用領域・前段・MASK・map・退避・IB照合の失敗、fence再送・100 ms時間切れ・IB残り・エラー割り込み、breadcrumb / 保存 / 復元の失敗、旧モード、親の失敗時の未実行、KeepCx を追加した。PIXLODENABLE を外す変更や T-1b への自動切り替えはしない。

ドライバ／ホスト試験のビルド・実行、版番号変更、署名、配置、実機実行、コミットは行っていない。

#### 9.21.49 v77 の結果（T-1、2026-11-14）：texture を貼った正方形が画面に出た

v77（20.0.2.77、oem135）。reboot 後、`EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2=31` で restart-device を 1 回実行した。D-0 は `E1000000 / 1080x2400 / 4320 / 22`。GpuProbeStatus 0、EpiGpuProbeStep 0xFFFF、デバイスは OK。スタックは GpuStackAtCx 0x11F60、GpuStackMin 0x11448。D-1・V-1・A-1 のあとに T-1 まで、StartDevice の中で続けて通った。机上試験の修正はない。

**GpuGmuT1：**
- Status 0、Reason 0、**Checks 0x3F**、AChecks 0x3F（A-1 も成功）、Prepared 1、IbBadCount 0、DescBad 0。
- RPTR / WPTR / shadow 2278 → **2287**、WptrWrites 1、Polls 1。RBBM 1、CX_BUSY bit23 0、割り込み・HW_FAULT・CP_INT・PROTECT・STATUS_1 すべて 0。IB1_BASE 0x70016400（残り 0）、MASK 0 / 0。global fault は前後とも 0。CB の FSR 0x400 / FSYNR は V-1 / A-1 と同じ古い値で、新しい fault はない（TP の読み出しはすべて map 内）。
- data[26..28] = CAFE0017 / CAFE0018 / **CAFE0019**。
- 正方形：偶数行・奇数行とも **12800 画素すべて完全一致**。MaxErr 0 / 0 / 0、TexelBad 0 / 0、SqZero 0、SqPad 0。
- 箱の残り：両パリティとも 19968 画素が退避値と同じ。箱の外の変化 0。
- 標本 8 点は期待値どおり（偶数行・奇数行とも）：FF101040、FFF010C0、FFF0F040、FF10F0C0、FF707040、FF90B0C0、FF101040（境界の直前）、FF303040（境界の直後）。箱の中の背景 2 点は退避値の 0。
- ring 走査 3407 dw で該当 0。保持 5000 ms、復元の不一致 0、Backup / Hold / Restore の Status はすべて 0。FenceUs 0（1 tick 未満）。

**分かったこと：**
- `CP_LOAD_STATE6_FRAG`（SS6_INDIRECT、SB6_FS_TEX）での sampler / texture 記述子の読み込み、`SP_FS_TEX_SAMP` / `SP_FS_TEX_CONST` / `SP_FS_TEX_COUNT`、`SP_FS_CONFIG` の NTEX / NSAMP が、Turnip の blit と同じ固定値で動いた。
- FS 本体が `(sy)end` だけでも、`SP_FS_PREFETCH_CMD` の TEX_PREFETCH_SAM が var0 の (s, t) で sample し、結果を r1.xyzw に入れた。
- linear 配置、pitch 64 B（詰め物は読まれない）、`UNNORM_COORDS` の最近傍、texel 境界の前後 1 画素まで、すべて期待どおり。FMT6_8_8_8_8_UNORM / WZYX で読んだ texel の dword が、そのまま画素の dword になった（誤差 0）。
- StartDevice の中で約 30 秒かかったが、start の失敗や bugcheck は出なかった。

**次：** texture を貼った正方形を A-1 の回転と組み合わせる、または GMEM（tile 描画）や ring の折り返しに進む。

#### 9.21.50 W-1 の提案：ring を 16 KB にして IB を ring の外に出し、ring を 2 周させる（文章仕様）

いままでは ring が 32 KB（IOVA 0x70010000..0x70018000 全体）で、0x4000 以降の IB・shader・頂点・data も ring の中にあった。そのため ring packet は dword 4096 未満に収め、折り返しを避けてきた。

W-1 では、`CP_RB_CNTL` の BUFSZ を 12 から 11 に下げて、ring を前半 16 KB（0x70010000..0x70014000、4096 dw）だけにする。こうすると、0x4000 以降の IB と data は、**1 byte も動かさず、SMMU の region も増やさずに ring の外**になる。そのうえで T-1 の IB9 を 1000 回呼び、ring を 2 周させる。折り返しの境目は 2 種類を確かめる。

- WPTR がちょうど 0 になる場合。
- packet が ring の末尾と先頭にまたがる場合。

途中で、1 packet ごとの投入と、8 packet をまとめた投入の両方を使う。

**前提の事実：**
- BUFSZ の意味：Linux は `MSM_GPU_RB_CNTL_DEFAULT` を `BUFSZ(ilog2(ring bytes / 8)) | BLKSZ(2)` としている（§9.20.1）。ring の大きさは `8 × 2^BUFSZ` B で、BUFSZ 11 なら 16 KB になる。値は `0x20B` で、BLKSZ 2 はそのまま。
- いままでの段階で ring packet が使った範囲は dword 0..2286（T-1 の終わりで WPTR 2287）で、すべて 4096 未満にある。したがって 16 KB の ring でも、T-1 までのすべての段階は、ring の境目に一度も触れずに同じように動くはずである。
- SMMU の ring region（0x70010000、0x8000、RW）は変えない。後半 16 KB は、ring の外の「IB / data 用のメモリ」として、いままでどおり map されたまま使う。
- CP が読むのは RPTR から WPTR までだけで、ring の大きさを超えた位置は先頭に戻る（Linux の `OUT_RING` は、packet の途中でも先頭に折り返して書く）。

**G-1 の変更（W-1 を指定したときだけ）：**
- `EpiGpuProbe2` の bit5（W-1）が立っているときだけ、G-1 で `CP_RB_CNTL` に `0x20B` を書く。それ以外は従来どおり `0x20C` のままにし、既存の段階の動きは変えない。
- G-1 trace の `Value[4]` にも書いた値を入れる。G-2 の「After が Value と一致」の確認は、そのまま 0x20B に対して働く。

**投入する packet：**
- packet i（i = 0..999）は 9 dw で、`70BF8003 70016400 00000000 0000006B 70460004 00000004 70017074 00000000 (0xB1000000|i)`。
- IB9（T-1 の textured quad）を呼び、CACHE_FLUSH_TS で data[29]（0x70017074）に i を書く。
- 書く位置は、packet i の j 語目が ring dword `(2287 + 9i + j) mod 4096`。
- 毎回 T-1 と同じ正方形を描き直すので、最後の画面は T-1 の期待画像と同じになる。

**投入の分け方（650 回）：**

| 投入 k | packet | 投入後の WPTR | 備考 |
|---|---|---|---|
| 0 | 0 | 2296 | |
| 199 | 199 | 4087 | |
| **200** | 200 | **0** | **WPTR がちょうど 0 になる**（1 回目の折り返し） |
| 201 | 201 | 9 | |
| 599 | 599 | 3591 | 1 packet ごとの投入はここまで |
| 600 | 600..607 | 3663 | ここから 8 packet ずつ（72 dw）まとめて投入する |
| 606 | 648..655 | 4095 | |
| **607** | 656..663 | 71 | **packet 656 が dword 4095 から始まり、1 語が末尾、8 語が先頭にまたがる**（2 回目の折り返し） |
| 649 | 992..999 | **3095** | 最後 |

- 投入 0..599 は 1 packet ずつ、投入 600..649 は 8 packet ずつ（50 回）で、合計 1000 packet。
- 書いた dword の総数は 9000 で、通算位置は 2287 → 11287、つまり 2 周する。最後の data[29] は `0xB10003E7`。

**手順（T-1 の復元の後、OOB 解除前）：**
1. 前段：次がすべて成り立つことを確かめる。不成立なら Reason 8 / 12 / 15 で未投入とする。
   - T-1 の Status が成功、Reason 0、Checks 0x3F。
   - RPTR / WPTR / shadow 2287、data[26..28] = CAFE0017 / CAFE0018 / CAFE0019。
   - `CP_RB_CNTL` を読み直して **0x20B**、MASK 0、data[29] が 0。
   - T-1 と同じ ring の照合（この時点ではまだ折り返していない）。
2. band の map と退避は T-1 と同じ。T-1 の復元後の band を改めて退避する。
3. ring の外の 16 KB（ring 先頭から 0x4000..0x8000）を pool に退避して、後で比べる。data[29] = 0xFFFFFFFF にする。
4. 投入 k = 0..649 について、次を繰り返す。
   1. その投入の packet をすべて、上の位置に 1 語ずつ書く（mod 4096）。バリアを置いて読み返し、もう一度バリアを置く。
   2. WPTR = 投入後の位置を書く。
   3. data[29] == `0xB1000000 | (その投入の最後の packet)`、かつ RPTR == WPTR == shadow == 投入後の位置になるまで待つ。1 回の上限は 100 ms。
   - **前の投入が終わってから次を書く**ので、CP がまだ読んでいない語を書き換えることはない。
   - 0 は正当な WPTR / RPTR / shadow の値である。0 を「未設定」の目印に使ってはいけない。
   - 待つ間に **RPTR ≥ 4096 を一度でも読んだら、すぐに止める（Reason 18）**。これは CP が ring を 32 KB のまま扱っている証拠である。
   - 64 投入ごとに breadcrumb `0x1D40 + k/64` を書く。毎回の flush はしない。間の delay も入れない。
5. 最後の投入の後で判定し、**2 秒保持**してから復元する。
6. 復元と照合は D-1 と同じ。途中で止まった場合も、band を map できていれば必ず復元する。

**ring の最後の内容：**
- 4096 語すべてに、最後に書いた packet の語が入っている。packet i の j 語目は位置 `(2287+9i+j) mod 4096` にあり、i の大きいものが残る。
- たとえば dword 0 と dword 4095 は packet 656、dword 3095 は packet 544 の語である。
- 実装は、この規則で期待値を計算して 4096 語を照合する。

**判定（Checks）：**
- bit0：T-1 成功（前段の条件すべて）、かつ `CP_RB_CNTL` が 0x20B。
- bit1：650 回の投入すべてが順に完了した。投入 200 の後に WPTR / RPTR / shadow が 0 になり、投入 607 で packet 656 がまたがった。最後に data[29] = 0xB10003E7、RPTR / WPTR / shadow 3095、idle、IB1 の残り 0、エラー割り込みなし。
- bit2：ring の 4096 語が上の規則と完全に一致し、ring の外の 16 KB が退避値と同じ。ただし data[26]、data[27]、data[29] の 3 語は除く。
- bit3：正方形が両パリティとも 12800 画素すべて T-1 の期待値と完全に一致する。
- bit4：箱の残りが両パリティとも 19968 画素すべて退避値と同じで、箱の外の band も退避値と同じ。
- bit5：復元後の band が退避値と完全に一致する。
- 期待値は **0x3F**。

**probe：** `EpiGpuProbe2` の bit5 を W-1 とする。W-1 は bit0..4 を必要とし、実行値は Probe 0xBFFFFE80 + Probe2 **63**。許す組み合わせは Probe2 ∈ {0, 1, 3, 7, 15, 31, 63} だけで、それ以外は status 6。0x20B を書くのは 63 のときだけである。

**診断 `GpuGmuW1`（REG_BINARY、ABI は実装側で固定）：**
- `Cp`（G2 形式）、`TChecks`、`TReason`、`RbCntlG1`（G-1 の After[4]）、`RbCntlLive`（前段で読んだ値）。
- `PubsDone`（期待値 650）、`PacketsDone`（1000）、`FailPub`、`FailPacket`、`FailData29`、`FailRptr`、`FailWptr`、`MaxRptrSeen`。
- 折り返しの記録：`WrapCount`（期待値 2）、`ZeroWptrPub`（200）、`ZeroSeenRptr`（投入 200 の完了時の RPTR、0）、`StraddlePub`（607）。
- 時間：`WaitMaxUs`、`WaitTotalUs`、`ElapsedMs`（投入 0 から最後の完了まで、`KeQueryInterruptTime`）。
- ring：`RingBad`、`RingFirst`、`RingValue`、`RingExpected`、`OutsideRingBad`、`OutsideRingFirst`、`OutsideRingOld`、`OutsideRingNew`。
- 画素：T-1 と同じ `Sq*` / `MaxErr[3]` / `TexelBad[2]` / `SqZero` / `SqPad` / `Box*` / `Outside*`、`Sample[20]`（T-1 と同じ 10 点）。
- レジスタと状態：`DataAfter[4]`（data[26..29]）、`CpInterrupt`、`CpProtect`、`CpStatus1`、`IbBaseLow / High`、`IbRemaining`、`GlobalStatus[2]`、`GlobalBefore[4]`、`GlobalAfter[4]`、`MaskBefore / After`。
- `ScanCount / ScanFirst / ScanDwords`：T-1 と同じ走査。ring 全体（`off < 0x4000`）と data `[0x7000, 0x7078)` を除外に加える。
- 後始末：`RestoreMismatch`、`RestoreFirst`、`HoldMs`、`Checks`、`Prepared`、`BackupStatus`、`HoldStatus`、`RestoreStatus`。
- breadcrumb は 0x1D00 番台。Reason 16 は 100 ms の上限、Reason 18 は RPTR ≥ 4096（ring の大きさが合わない）。

**危険と対策：**
- **CP が BUFSZ 11 を 32 KB のまま扱っていた場合：** 投入 200 で WPTR を 0 にすると、CP は 4087 から 8191 まで読み進める。その範囲の 0x4000 以降にある R-1 の IB5 や 0 の語を、ring packet として実行してしまう。
  - 対策 1：0x20B の読み戻しを前段で確かめる。
  - 対策 2：投入 200 の待ちで RPTR ≥ 4096 を見たら、すぐ止める（Reason 18）。
  - 対策 3：エラー割り込み（opcode error など）でも止まる。
  - いずれの場合も、band の復元と GX の後始末は通常どおり行う。CP_RB_CNTL の意味は Linux / Mesa と同じなので、起こる見込みは低い。
- **0x20B で G-2 の ME_INIT や前の段階が通らない場合：** W-1 を指定したときだけ 0x20B にするので、Probe2 = 31 以下に戻せば従来どおりに動く。
- **時間：** 650 回の投入と 1000 回の描き直しは、それぞれ 1 tick 未満で終わる見込みで、全体で 1〜2 秒、保持を足して約 3〜4 秒。StartDevice 全体では約 33 秒になる。長すぎる兆候が出たら、A-1 の FRAMES を減らす。
- **後の段階への影響：** W-1 の後は ring の中身が置き換わる。これより後の段階（GMEM、回る textured quad）の前段照合は、ring[0..2286] ではなく W-1 の最後の状態（WPTR 3095、上の ring の規則）で行う。

**本物の IB 用のバッファ（別の SMMU region）について：** 将来、IB を動的に確保する段階では、ring とは別の buffer を map する。これは SMMU の region を追加する作業なので、ユーザーの担当として別の段階で扱う。W-1 は、そのための前提（ring の外の IB で正しく動き、ring を何周でも使えること）を、今の map のままで確かめる段階である。

**生成器：** scratchpad の `tools/w1ring.py`。投入表、折り返しの位置、ring の最後の内容の規則を出力する。

**この後：** 2（GMEM）、1（回る textured quad）の順に進める。


#### 9.21.51 W-1 の実装（v78 で実機成功、§9.21.52）

§9.21.50 を実装した。実行値は `EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2=63`。Probe2 は 0 / 1 / 3 / 7 / 15 / 31 / 63 を許し、0以外は Probe が上記と完全一致する必要がある。W-1 は T-1 までの全段を必須とする。

W-1 指定時だけ G-1 の Value[4] を20Bにし、CP_RB_CNTL にその値を書く。指定しない場合は20Cのままである。G-1 の After[4] と Value[4] の一致を既存の G-2 前提検査で求めるため、20Bを読み戻せなければ SQE / ME_INIT に進まない。ring の SMMU region は8000 Bのまま、IB・shader・頂点・data の配置も変更しない。

T-1 の成功・復元後、同じ OOB 内で前段の ring / IB / shader / 頂点 / data、native RPTR / WPTR / shadow 2287、MASK 0、CP_RB_CNTL の20B、G-1 After[4]の20B、data[29]=0を再確認する。T-1 の未使用部分も0を確認する。親の未成功は Reason 8、前提不一致は12、MASK は15で未投入となる。

framebuffer の120000 Bと ring 外側の4000 Bを、1つの非ページプール124000 Bに退避する。CPU map は framebuffer だけで、外側16 KBは既存 ring region の CPU Va から読む。新しい SMMU region / map は増やさない。data[29] を FFFFFFFF にし、前半600回は1 packet、後半50回は8 packetを、全語 mod4096 で書く。読み返しとバリアの後にWPTRを更新する。

次の投入を書けるのは、前の投入の最後の packet の固有 fence と native RPTR / WPTR / shadow の一致を確認した後だけ。0も正当な値として比較する。1回の投入は100 msまでで、AHB fenced write は従来どおり2 ms・200再送を上限とする。AHB再送中も RPTR を読み、範囲を確認してから再送する。最後の投入では RBBM / CX_BUSY の idle と IB残り0も上限内に要求する。間の delay は入れない。

native RPTR または shadow が4096以上なら **Reason 18** で即座に止め、その後の投入・CP/RBBMの診断レジスタ読み取りを省く。範囲外の検出は、通常の診断失敗より優先して残す。Reason 16は100 msの完了時間切れ、10はAHBの時間切れ。後の診断でも観測したRPTRを検査する。

最後の ring は、位置 p に対して、11286以下で p と mod4096 が等しい最大の絶対位置を求め、その packet 番号・語番号から期待値を計算する。4096語の期待配列をカーネルスタックには作らない。ring 外側は退避値と全語を比較するが、data[26]、[27]、[29] だけは除く。data[28]は比較対象のままである。画素判定は T-1 と同じ誤差0。完了後に2秒保持して framebuffer を復元・照合する。途中失敗や診断失敗では保持を省略し、退避済みの framebuffer の復元と CPU unmap を必ず行う。

ring とIB/dataの内容は元に戻さない。正常終了時は通常のGX後始末・SMMU Disable / unmap / freeへ進み、KeepCx時は既存のGMU_TESTがメモリを保持する。W-1 trace は GMU_BOOT_TRACES のプールメンバで、cleanup / keep の両方で保存してから解放する。

`GpuGmuW1` は **REG_BINARY、552 B（138 DWORD）**。すべて ULONG / NTSTATUS、順序は以下。

```text
Cp (140 B、G2 形式), TChecks, TReason, RbCntlG1, RbCntlLive
PubsDone, PacketsDone, FailPub, FailPacket, FailData29, FailRptr, FailWptr, MaxRptrSeen
WrapCount, ZeroWptrPub, ZeroSeenRptr, StraddlePub, WaitMaxUs, WaitTotalUs, ElapsedMs
RingBad, RingFirst, RingValue, RingExpected, OutsideRingBad, OutsideRingFirst, OutsideRingOld, OutsideRingNew
SqGoodEven, SqGoodOdd, SqBad, SqFirst, SqValue, SqExpected, MaxErr[3], TexelBad[2], SqZero, SqPad
BoxGoodEven, BoxGoodOdd, BoxBad, BoxFirst, BoxValue, BoxOld
OutsideChanged, OutsideFirst, OutsideOld, OutsideNew, Sample[20], DataAfter[4]
CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining
GlobalStatus[2], GlobalBefore[4], GlobalAfter[4], MaskBefore, MaskAfter
ScanCount, ScanFirst, ScanDwords, RestoreMismatch, RestoreFirst, HoldMs, Checks, Prepared
BackupStatus, HoldStatus, RestoreStatus
```

Checks は仕様の6項目、期待値3F。bit0は親だけでなく前段全体と20Bの確認後に立てる。PubsDone / PacketsDone は完了した数で、WrapCountも完了した投入がまたいだ境界の数。ZeroWptrPub / ZeroSeenRptr は投入完了時に記録し、ZeroSeenRptr=0は実測値である。StraddlePubは packet656を含む投入が完了した番号。FailPacket はその投入の最後のpacket（待ったfenceの番号）、FailRptr / Wptrは安全に読めた最後の値である。MaxRptrSeen は native / shadow 両方の観測値の最大。

RingFirst は ring 内の DWORD 番号0..4095、OutsideRingFirst は割り当て先頭からのバイト位置4000..7FFC。SqFirst / BoxFirst / OutsideFirst / RestoreFirst は framebuffer band内バイト位置で、Sample / TexelBad / MaxErr の順は T-1 と同じ。DataAfter は data[26..29]。走査は仕様の範囲を除く1597 DWORD。未記録・該当なしは FFFFFFFF、未実行StatusはNOT_FOUND。PubsDone / PacketsDone / MaxRptrSeen / WrapCount / WaitMaxUs / WaitTotalUs / HoldMs / Checks / Prepared は0で初期化する。時間は KeQueryInterruptTime、待ち時間にはAHB再送も含む。

| breadcrumb | 内容 |
|---|---|
| 0x1D00 / 0x1D01 | CP診断用2ページ map / 前段・RB_CNTL・MASK・RPTR範囲 |
| 0x1D02 / 0x1D08 / 0x1D03 | 元のglobal fault / framebufferとring外側の退避 / data29の準備 |
| 0x1D40〜0x1D4A | k=0,64,...,640 の進行記録。個々の待ちの中ではregistryを書かない |
| 0x1D10〜0x1D1B / 0x1D20 | 従来と同じCP診断12項目（範囲外検出後は省略） / 後のglobal fault |
| 0x1D30 / 0x1D31 / 0x1D32 | 保持前の保存・flushと2秒待機 / 必須復元 / 復元後の全域照合 |

生成器 w1ring.py の規則を読み、独立した書き込みモデルとの静的照合で650投入・1000packet・2周、投入200のWPTR0、投入607の末尾1語／先頭8語、最終WPTR3095、4096語の最終内容、552 BのABI、1597語の走査を確認した。shim は W-1 の準備後だけ折り返しを解釈し、8 packet のまとめ投入、0のWPTR、packet順序、遅延fence、範囲外RPTRを模擬する。最終画像はT-1のpeerを再利用するが、実際のCP / TPを実行するものではない。

試験ケースには成功、最終ring／外側破壊（data28を含む）、両RPTRの範囲外、AHB再送前の範囲外検出、途中の停止・誤ったfence・IRQエラー、前提・map・退避・粗い進行記録・診断保存・復元の失敗、AHB再送、20Bを読み戻せない場合のME_INIT前停止、旧モード20C、親の失敗時の未実行、KeepCxを追加した。ドライバ／ホスト試験のビルド・実行、版番号変更、署名、配置、実機実行、コミットは行っていない。

#### 9.21.52 W-1 の実機結果（v78、DriverVer 20.0.2.78）：成功、ring 16 KB で 2 周、IB は ring の外

実行値は Probe 0xBFFFFE80 + Probe2 63。GpuProbeStatus 0、GpuGmuStatus 0、step FFFF、デバイスは正常（CM_PROB_NONE）。スタックは GpuStackAtCx 0x11F60、GpuStackMin 0x11428。`GpuGmuW1` は 552 B（138 ULONG）、`GpuGmuT1` は 468 B。

**判定：** `Checks` **0x3F**、Reason 0、Prepared 1。T-1 の Checks も 0x3F（TReason 0）。

**ring の大きさ：**
- `RbCntlG1` と `RbCntlLive` は、どちらも **0x20B**。
- `MaxRptrSeen` は **4095** で、4096 以上を一度も読まなかった。CP は BUFSZ 11 を 16 KB の ring として扱っている。

**投入と折り返し：**
- `PubsDone` 650、`PacketsDone` 1000。Fail* はすべて 0xFFFFFFFF（失敗なし）。
- `WrapCount` 2、`ZeroWptrPub` 200、`ZeroSeenRptr` 0、`StraddlePub` 607。どちらの境目（WPTR がちょうど 0、packet が末尾と先頭にまたがる）も、仕様どおりに通った。
- 最後は WPTR / RPTR / shadow が **0xC17（3095）**。WptrWrites は 0x28A（650）、`DataAfter` は CAFE0017 / CAFE0018 / CAFE0019 / **B10003E7**。
- IB1 の base は 0x70016400、残りは 0。CpInterrupt、CpProtect、CpStatus1、IntStatus、CpHwFault、FaultStatus はすべて 0。

**時間：**
- `ElapsedMs` は **109**。1000 回の描き直しを含めて約 0.1 秒で、仕様の見積もり（1〜2 秒）より大幅に短い。
- `WaitTotalUs` 93920、`WaitMaxUs` 15785。最大値は tick の丸めによるもので、100 ms の上限には遠い。

**ring と外側のメモリ：**
- `RingBad` 0：4096 語すべてが最後の ring の規則と一致した。
- `OutsideRingBad` 0：ring の外の 16 KB は、除外した 3 語以外は変わっていない。
- `ScanCount` 0（ScanDwords 1597）。GlobalStatus、GlobalBefore / After、MASK は前後とも 0。

**画面：**
- 正方形は `SqGoodEven` / `SqGoodOdd` が 12800 / 12800、`SqBad` 0。MaxErr 0 / 0 / 0、TexelBad 0 / 0、SqZero 0、SqPad 0。
- 箱の残りは `BoxGoodEven` / `BoxGoodOdd` が 19968 / 19968、`BoxBad` 0。`OutsideChanged` 0。
- `Sample` は T-1 の期待値と同じ（例：FF101040、FFF010C0、FFF0F040、FF10F0C0、FF707040、FF90B0C0、FF303040）。

**後始末：** HoldMs 2000、`RestoreMismatch` 0。BackupStatus、HoldStatus、RestoreStatus はすべて 0。

**SMMU の残り値：** Fsr 0x400、FarHigh 0x1F634、Fsynr 0xF001B は、v77 / v78 の T-1 の Cp にも同じ値がある。以前から残っている値で、W-1 で新しく出たものではない。FaultStatus は 0。

**わかったこと：**
- `CP_RB_CNTL` の BUFSZ は Linux と同じ意味（ring = 8 × 2^BUFSZ B）。
- CP は ring の外の IB を、ring を何周させても正しく実行する。packet が ring の境目をまたいでも、WPTR = 0 の発行でも問題ない。
- これより後の段階の前段照合は、W-1 の最後の状態（WPTR 3095、ring の規則）を基準にする。

**次：** 2（GMEM / tile rendering）の仕様を書く。

#### 9.21.53 M-1 の提案：GMEM（tile 描画）で T-1 の正方形を描き、clear・load・store を確かめる（文章仕様）

いままでの描画は、すべて sysmem に直接描いていた（`BUFFERS_IN_SYSMEM`、`RM6_BYPASS`、RB_CCU_CNTL 0x10000000）。M-1 では、Adreno 本来の描き方である GMEM（GPU 内蔵の 512 KB のメモリ）を使う tile 描画を初めて行う。

- 画面を 128×64 画素の tile（bin）に分け、tile ごとに GMEM の上で描く。
- 描いた結果は BLIT event で sysmem に書き戻す（store、resolve）。
- 描く前の GMEM は、パス A では clear（単色で塗る）、パス B では load（sysmem から読み込む、unresolve）で用意する。
- 描く内容は T-1 の textured quad（IB9 の state と draw）をそのまま使う。shader、texture、頂点は T-1 のものを、書き直さずに使う。
- hardware binning（VSC、visibility stream）は使わない。CP_SET_VISIBILITY_OVERRIDE 1 で、どの tile でもすべての draw を実行する（Turnip の `use_hw_binning() == false` の経路）。

**前提の事実（Mesa / Linux の写しで確かめた値）：**
- GMEM は 512 KB（`a6xx_catalog.c` の chip id 0x06030500、`.gmem = SZ_512K`）。
- CCU（`freedreno_devices.py` の a6xx_base と A635）：num_ccu 2、`sysmem_per_ccu_color_cache_size` 64 KB、`gmem_ccu_color_cache_fraction` QUARTER（2）、`has_gmem_fast_clear` 真、`concurrent_resolve` 偽。
  - Turnip（`tu_device.cc`）の `ccu_offset_gmem` は `gmem_size − (num_ccu × 64 KB) / 4` で、**0x78000**。
  - GMEM 描画中の RB_CCU_CNTL は、COLOR_OFFSET 0x78000（bit23..31 に 0x78）と COLOR_CACHE_SIZE QUARTER（bit21..22 に 2）で **0x3C400000**。DEPTH_OFFSET 0、GMEM_FAST_CLEAR_DISABLE 0、CONCURRENT_RESOLVE 0。
  - sysmem に戻すときは、いままでの **0x10000000**。
  - GMEM のうち 0..0x78000 を tile に使ってよい。tile 1 枚（128×64×4 B = 32 KB）は GMEM の 0 番地に置く。
- 揃え：`tile_align_w / h` は 32 / 16、`gmem_align_w / h` は 16 / 4。
  - BLIT event による store は 16×4 単位でしか書けない。
  - Turnip は blit scissor を外側に揃え（`tu6_emit_blit_scissor(align=true)`）、揃わない場合は別の遅い経路（`tu_attachment_store_unaligned`）を使う。
- bin の大きさ：GRAS_BIN_CONTROL / RB_BIN_CONTROL の BINW は 32 画素単位（bit0..5）、BINH は 16 画素単位（bit8..14）。
  - 128×64 なら 0x404。
  - RENDER_MODE 0（RENDERING_PASS）、BUFFERS_LOCATION 0（BUFFERS_IN_GMEM）。
- CP_SET_MARKER（Linux `adreno_pm4.xml` の新しい名前）：
  - RM6_DIRECT_RENDER 1（旧 RM6_BYPASS）、RM6_BIN_RENDER_START 4、RM6_BIN_RESOLVE 6、RM6_BIN_RENDER_END 7。
  - USES_GMEM は **bit4**。bit8 の MARKER_MODE は立てない。
  - Turnip の順序は `tu6_emit_tile_select` → draw → `tu6_emit_tile_store` → WFI → `RM6_BIN_RENDER_END`。M-1 では 0x14 → 描画 → 0x16 → store → WFI → 7 になる。
- event：
  - BLIT（CCU_RESOLVE）は 30（0x1E）で、seqno なし（1 dw）。
  - Turnip の `FD_CCU_CLEAN_BLIT_CACHE` は、A6XX では PC_CCU_RESOLVE_TS（26、0x1A）。「BLIT が使う小さな cache を flush する」TS event である。
- RB_BLIT_INFO の TYPE：STORE 0、STORE_AND_CLEAR 1、CLEAR 2、LOAD 3。clear は CLEAR_MASK 0xF（bit4..7）も立てて 0xF2。
- RB_BLIT_DST_INFO：TILE6_LINEAR、MSAA_ONE、WZYX、FMT6_8_8_8_8_UNORM（0x30 を bit7 から）で **0x1800**。
  - RB_BLIT_DST は 64 B 境界が必要。BASEA 0x71008A00 / BASEB 0x71009AC0 は条件を満たす（MRT と同じアドレス）。
  - RB_BLIT_DST_PITCH は MRT と同じ 8640 B（raw 135 = 0x87）。
- 書き戻し先のアドレス：Turnip は RB_BLIT_DST に image の先頭を入れ、tile の位置は hardware が window offset から足す。M-1 も同じく、パスごとに MRT と同じ BASE を入れる。
- clear 色：`pack_blit_event_clear_value` は R8G8B8A8 の場合、DW0 にメモリ上の 1 画素と同じ形の値を入れる。
  - M-1 の clear 色は **0xFF2E5A8C**。
  - 下位 byte が texel の 0x40 / 0xC0 と違い、白とも黒とも違う。

**パスと tile：**
- 画素の配置はいままでどおり。パス A は偶数行、パス B は奇数行に描く。パス B の座標は画面より 8 画素右にずれる（BASEB = 奇数行の先頭 − 32 B）。
- パスごとの blit scissor（パス座標、16×4 に外側へ揃える）。どちらも箱（列 412..667）より少し広い。
  - パス A：x 400..671、y 0..127。画面では偶数行の列 400..671。
  - パス B：x 416..687、y 0..127。画面では奇数行の列 408..679。
- tile の格子はパス座標の 0 から始まる。tx 3..5（x 384..767）、ty 0..1（y 0..127）の 6 枚を使う。
  - どちらのパスも同じ 6 枚を使う。
  - 正方形（パス A の x 460..619、パス B の x 468..627、y 24..103）は、tile の境目で 4 つに分かれる。
  - 正方形の画素数（パリティ、tx、ty）：A の (3,0) / (3,1) が 2080、(4,0) / (4,1) が 4320。B の (3,0) / (3,1) が 1760、(4,0) / (4,1) が 4640。tx 5 には正方形がない。
- tile の順は ty を外側、tx を内側にする：(3,0)、(4,0)、(5,0)、(3,1)、(4,1)、(5,1)。tile k（0..11）のうち、0..5 がパス A、6..11 がパス B。

**期待する画面**（W-1 の復元の後、band が退避値と同じ状態から始める）：
- パス A（偶数行）：
  - 正方形の 12800 画素は T-1 の texel。
  - blit scissor の中で正方形の外（列 400..671、22016 画素）は clear 色 0xFF2E5A8C。箱の外の列 400..411 と 668..671 も含む。
  - それ以外は退避値のまま。
- パス B（奇数行）：
  - 正方形の 12800 画素は T-1 の texel。
  - それ以外（箱の残り 19968 画素、列 408..411 / 668..679、ほかすべて）は退避値のまま。load してから store するので、変わらないはずである。
- この組み合わせで、次の失敗を見分けられる。
  - GMEM を経由せずに sysmem に直接描いた場合：パス A では store が clear 色で上書きするので、正方形が消える。
  - load が効かない場合：パス B の残りが、GMEM に残ったパス A の内容（clear 色と正方形の断片）になる。
  - clear が効かない場合：パス A の残りが clear 色にならない。
  - window offset が違う場合：正方形の位置がずれる。
  - blit scissor の揃えが違う場合：scissor の外が変わる。

**配置**（どれも ring の外。R0 = 0x70010000）：

| 名前 | IOVA | 大きさ | 中身 |
|---|---|---|---|
| IB10S | 0x70015B80 | 45 dw | 設定（CCU を GMEM へ、bin、blit の共通レジスタ） |
| IB10PA | 0x70015C40 | 21 dw | パス A の state（screen scissor、VB C、MRT / blit の宛先 BASEA、blit scissor） |
| IB10PB | 0x70015CC0 | 21 dw | パス B の state（VB D、BASEB） |
| IB10TA | 0x70015D40 | 23 dw | パス A の tile 本体（clear → draw → store） |
| IB10TB | 0x70015DC0 | 23 dw | パス B の tile 本体（load → draw → store） |
| IB10E | 0x70015E40 | 30 dw | 後始末（CCU を sysmem へ、bin / window を sysmem の値へ戻す） |
| SEL0..11 | 0x70017840 + 0x40×k | 16 dw ずつ | tile k の選択（marker 0x14、window scissor、window offset） |
| data[30..41] | 0x70017078 + 4k | 12 dw | tile k の後の PC_CCU_RESOLVE_TS：0xB2000000｜k |
| data[42] | 0x700170A8 | 1 dw | ring の CACHE_FLUSH_TS：0xCAFE001A |
| data[43] / [44] | 0x700170AC / B0 | 2 dw | IB10S の PC_CCU_FLUSH_COLOR_TS / DEPTH_TS：0xB2000100 / 0xB2000101 |

- 使う範囲は 0x5B80..0x5EB8、0x7078..0x70B4、0x7840..0x7B40。どれも W-1 の走査で除外していなかった（0 であることを確かめた）範囲にある。
- IB9、FS4、VB C / D、texture などの T-1 の内容は、読み直すだけで書き換えない。

**IB10S**（0x70015B80）：

| # | 位置 | packet | header | 値 | 意味 |
|---|---|---|---|---|---|
| 1 | 0 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x700170AC、0、0xB2000100 | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[43] |
| 2 | 5 | pkt7 0x46 ×4 | 0x70460004 | 0x1C、0x700170B0、0、0xB2000101 | CP_EVENT_WRITE PC_CCU_FLUSH_DEPTH_TS -> data[44] |
| 3 | 10 | pkt7 0x46 ×1 | 0x70460001 | 0x19 | CP_EVENT_WRITE PC_CCU_INVALIDATE_COLOR |
| 4 | 12 | pkt7 0x46 ×1 | 0x70460001 | 0x18 | CP_EVENT_WRITE PC_CCU_INVALIDATE_DEPTH |
| 5 | 14 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 6 | 15 | pkt4 0x8E07 ×1 | 0x408E0701 | 0x3C400000 | RB_CCU_CNTL (GMEM: COLOR_OFFSET 0x78000, COLOR_CACHE_SIZE QUARTER) |
| 7 | 17 | pkt7 0x1D ×1 | 0x709D0001 | 0 | CP_SKIP_IB2_ENABLE_GLOBAL |
| 8 | 19 | pkt4 0x8800 ×2 | 0x48880002 | 0x200404、0x10 | RB_BIN_CONTROL (128x64, GMEM), RB_RENDER_CNTL (CCUSINGLECACHELINESIZE 2) |
| 9 | 22 | pkt4 0x80A1 ×1 | 0x4880A101 | 0x200404 | GRAS_BIN_CONTROL |
| 10 | 24 | pkt4 0x88D3 ×1 | 0x4088D301 | 0x404 | RB_BIN_CONTROL2 |
| 11 | 26 | pkt4 0xA007 ×1 | 0x40A00701 | 0 | VFD_MODE_CNTL (RENDERING_PASS) |
| 12 | 28 | pkt4 0x88D0 ×1 | 0x4088D001 | 0 | RB_UNKNOWN_88D0 |
| 13 | 30 | pkt4 0x88D5 ×2 | 0x4088D502 | 0、0 | RB_BLIT_GMEM_MSAA_CNTL (1 sample), RB_BLIT_BASE_GMEM 0 |
| 14 | 33 | pkt4 0x88DB ×4 | 0x4888DB04 | 0、0、0、0 | RB_BLIT_DST_ARRAY_PITCH, RB_BLIT_FLAG_DST lo/hi, RB_BLIT_FLAG_DST_PITCH |
| 15 | 38 | pkt4 0x88DF ×4 | 0x4088DF04 | 0xFF2E5A8C、0、0、0 | RB_BLIT_CLEAR_COLOR_DW0..3 |
| 16 | 43 | pkt4 0x8827 ×1 | 0x48882701 | 0 | RB_MRT[0].BASE_GMEM |

**IB10PA**（0x70015C40）：

| # | 位置 | packet | header | 値 | 意味 |
|---|---|---|---|---|---|
| 1 | 0 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x19C、0x7F029B | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 2 | 3 | pkt4 0xA010 ×4 | 0x40A01004 | 0x70016900、0、0xC0、0x20 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 3 | 8 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71008A00、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 4 | 13 | pkt4 0x88D1 ×2 | 0x4888D102 | 0x190、0x7F029F | RB_BLIT_SCISSOR_TL/BR |
| 5 | 16 | pkt4 0x88D7 ×4 | 0x4888D704 | 0x1800、0x71008A00、0、0x87 | RB_BLIT_DST_INFO, RB_BLIT_DST lo/hi, RB_BLIT_DST_PITCH |

**IB10PB**（0x70015CC0）：IB10PA と同じ形で、値だけが違う。

| # | 位置 | packet | header | 値 | 意味 |
|---|---|---|---|---|---|
| 1 | 0 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x1A4、0x7F02A3 | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 2 | 3 | pkt4 0xA010 ×4 | 0x40A01004 | 0x700169C0、0、0xC0、0x20 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 3 | 8 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71009AC0、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 4 | 13 | pkt4 0x88D1 ×2 | 0x4888D102 | 0x1A0、0x7F02AF | RB_BLIT_SCISSOR_TL/BR |
| 5 | 16 | pkt4 0x88D7 ×4 | 0x4888D704 | 0x1800、0x71009AC0、0、0x87 | RB_BLIT_DST_INFO, RB_BLIT_DST lo/hi, RB_BLIT_DST_PITCH |

**IB10TA**（0x70015D40）：

| # | 位置 | packet | header | 値 | 意味 |
|---|---|---|---|---|---|
| 1 | 0 | pkt7 0x64 ×1 | 0x70640001 | 1 | CP_SET_VISIBILITY_OVERRIDE |
| 2 | 2 | pkt7 0x63 ×1 | 0x70E30001 | 0 | CP_SET_MODE |
| 3 | 4 | pkt4 0x88E3 ×1 | 0x4088E301 | 0xF2 | RB_BLIT_INFO (CLEAR, mask 0xF) |
| 4 | 6 | pkt7 0x46 ×1 | 0x70460001 | 0x1E | CP_EVENT_WRITE BLIT (CLEAR, mask 0xF) |
| 5 | 8 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 6 | 9 | pkt7 0x38 ×3 | 0x70388003 | 0x84、1、6 | CP_DRAW_INDX_OFFSET (TRILIST, AUTO_INDEX, 1 instance, 6 vertices) |
| 7 | 13 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 8 | 14 | pkt7 0x65 ×1 | 0x70E50001 | 0x16 | CP_SET_MARKER RM6_BIN_RESOLVE | USES_GMEM |
| 9 | 16 | pkt4 0x88E3 ×1 | 0x4088E301 | 0 | RB_BLIT_INFO (STORE) |
| 10 | 18 | pkt7 0x46 ×1 | 0x70460001 | 0x1E | CP_EVENT_WRITE BLIT (STORE) |
| 11 | 20 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 12 | 21 | pkt7 0x65 ×1 | 0x70E50001 | 7 | CP_SET_MARKER RM6_BIN_RENDER_END |

**IB10TB**（0x70015DC0）：IB10TA と同じで、#3 / #4 だけが LOAD（RB_BLIT_INFO 3）になる。

| # | 位置 | packet | header | 値 | 意味 |
|---|---|---|---|---|---|
| 1 | 0 | pkt7 0x64 ×1 | 0x70640001 | 1 | CP_SET_VISIBILITY_OVERRIDE |
| 2 | 2 | pkt7 0x63 ×1 | 0x70E30001 | 0 | CP_SET_MODE |
| 3 | 4 | pkt4 0x88E3 ×1 | 0x4088E301 | 3 | RB_BLIT_INFO (LOAD) |
| 4 | 6 | pkt7 0x46 ×1 | 0x70460001 | 0x1E | CP_EVENT_WRITE BLIT (LOAD) |
| 5 | 8 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 6 | 9 | pkt7 0x38 ×3 | 0x70388003 | 0x84、1、6 | CP_DRAW_INDX_OFFSET (TRILIST, AUTO_INDEX, 1 instance, 6 vertices) |
| 7 | 13 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 8 | 14 | pkt7 0x65 ×1 | 0x70E50001 | 0x16 | CP_SET_MARKER RM6_BIN_RESOLVE | USES_GMEM |
| 9 | 16 | pkt4 0x88E3 ×1 | 0x4088E301 | 0 | RB_BLIT_INFO (STORE) |
| 10 | 18 | pkt7 0x46 ×1 | 0x70460001 | 0x1E | CP_EVENT_WRITE BLIT (STORE) |
| 11 | 20 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 12 | 21 | pkt7 0x65 ×1 | 0x70E50001 | 7 | CP_SET_MARKER RM6_BIN_RENDER_END |

**IB10E**（0x70015E40）：最後のレジスタの値は、W-1 の後（T-1 のパス B の後）と同じに戻す。

| # | 位置 | packet | header | 値 | 意味 |
|---|---|---|---|---|---|
| 1 | 0 | pkt7 0x46 ×1 | 0x70460001 | 0x19 | CP_EVENT_WRITE PC_CCU_INVALIDATE_COLOR |
| 2 | 2 | pkt7 0x46 ×1 | 0x70460001 | 0x18 | CP_EVENT_WRITE PC_CCU_INVALIDATE_DEPTH |
| 3 | 4 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 4 | 5 | pkt4 0x8E07 ×1 | 0x408E0701 | 0x10000000 | RB_CCU_CNTL (back to sysmem) |
| 5 | 7 | pkt4 0x8800 ×2 | 0x48880002 | 0xC00000、0 | RB_BIN_CONTROL (BUFFERS_IN_SYSMEM), RB_RENDER_CNTL 0 |
| 6 | 10 | pkt4 0x80A1 ×1 | 0x4880A101 | 0xC00000 | GRAS_BIN_CONTROL |
| 7 | 12 | pkt4 0x88D3 ×2 | 0x4088D302 | 0、0 | RB_BIN_CONTROL2, RB_WINDOW_OFFSET2 |
| 8 | 15 | pkt4 0x8890 ×1 | 0x48889001 | 0 | RB_WINDOW_OFFSET |
| 9 | 17 | pkt4 0xB4D1 ×1 | 0x48B4D101 | 0 | SP_WINDOW_OFFSET |
| 10 | 19 | pkt4 0xB307 ×1 | 0x48B30701 | 0 | SP_TP_WINDOW_OFFSET |
| 11 | 21 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x1A4、0x7F02A3 | GRAS_SC_WINDOW_SCISSOR_TL/BR (T-1 pass B value) |
| 12 | 24 | pkt4 0x840A ×2 | 0x48840A02 | 0x1A4、0x7F02A3 | GRAS_2D_RESOLVE_CNTL_1/2 (T-1 pass B value) |
| 13 | 27 | pkt7 0x65 ×1 | 0x70E50001 | 1 | CP_SET_MARKER RM6_DIRECT_RENDER |
| 14 | 29 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |

**SEL k**（0x70017840 + 0x40×k）：tile (tx, ty) の左上を (x1, y1) = (128·tx, 64·ty)、右下を (x1+127, y1+63) とする。下は SEL0（tile (3,0)、左上 (384, 0)）。

| # | 位置 | packet | header | 値 | 意味 |
|---|---|---|---|---|---|
| 1 | 0 | pkt7 0x65 ×1 | 0x70E50001 | 0x14 | CP_SET_MARKER RM6_BIN_RENDER_START | USES_GMEM |
| 2 | 2 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x180、0x3F01FF | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 3 | 5 | pkt4 0x840A ×2 | 0x48840A02 | 0x180、0x3F01FF | GRAS_2D_RESOLVE_CNTL_1/2 |
| 4 | 8 | pkt4 0x8890 ×1 | 0x48889001 | 0x180 | RB_WINDOW_OFFSET |
| 5 | 10 | pkt4 0x88D4 ×1 | 0x4888D401 | 0x180 | RB_WINDOW_OFFSET2 |
| 6 | 12 | pkt4 0xB4D1 ×1 | 0x48B4D101 | 0x180 | SP_WINDOW_OFFSET |
| 7 | 14 | pkt4 0xB307 ×1 | 0x48B30701 | 0x180 | SP_TP_WINDOW_OFFSET |

- SEL k の tile は `(tx, ty) = [(3,0),(4,0),(5,0),(3,1),(4,1),(5,1)][k mod 6]`。
- window offset の 4 つ（RB / RB2 / SP / SP_TP）には (x1, y1) を入れる。window scissor と 2D_RESOLVE_CNTL には (x1, y1)..(x1+127, y1+63) を入れる。
- 値の例：(3,0) は offset 0x180、BR 0x3F01FF。(5,1) は offset 0x400280、BR 0x7F02FF。

**ring packet**（1 回の投入、177 dw、WPTR 3095 → 3272）：
1. `CP_INDIRECT_BUFFER` で IB10S（45 dw）、IB10PA（21 dw）を呼ぶ。
2. k = 0..11 について、次を並べる。
   - k = 6 の前に `CP_INDIRECT_BUFFER` IB10PB（21 dw）。
   - `CP_INDIRECT_BUFFER` SEL k（16 dw）。
   - `CP_INDIRECT_BUFFER` IB10TA（k < 6）または IB10TB（k ≥ 6）（23 dw）。
   - `CP_EVENT_WRITE` PC_CCU_RESOLVE_TS（0x70460004、26、data[30+k]、0、0xB2000000｜k）。
3. `CP_INDIRECT_BUFFER` IB10E（30 dw）。
4. `CP_EVENT_WRITE` CACHE_FLUSH_TS（0x70460004、4、0x700170A8、0、0xCAFE001A）。
- 先頭の 21 dw は `70BF8003 70015B80 0 2D 70BF8003 70015C40 0 15 70BF8003 70017840 0 10 70BF8003 70015D40 0 17 70460004 1A 70017078 0 B2000000`。
- 3095 + 177 = 3272 < 4096 なので折り返さない。

**Turnip と違えたところ：**
- GRAS_BIN_CONTROL / RB_BIN_CONTROL：Turnip は LRZ feedback の mask（EARLY_LRZ_LATE_Z）を立てる。M-1 は LRZ を使わないので、mask 0、FORCE_LRZ_WRITE_DIS 1 にした（0x00200404）。
- tile ごとに PC_CCU_RESOLVE_TS を出して、進み具合を data[30..41] に残す。Turnip はこれを render pass の最後に 1 回だけ出す。
- 各 BLIT event と draw の後に CP_WAIT_FOR_IDLE を置く。Turnip は flush の追跡で省くが、M-1 は順序を確実にするほうを選ぶ。
- 描画の state（IB9 の S の部分）は、T-1 / W-1 で入ったまま使う。IB9 は呼ばない。パスごとの部分は IB10PA / PB が書く。
- RB_RENDER_CNTL は、GMEM 中は Turnip と同じ 0x10 にする。終わりに D-1 以来の 0 へ戻す。

**手順（W-1 の復元の後、OOB 解除前）：**
1. 前段：次がすべて成り立つことを確かめる。不成立なら Reason 8 / 12 / 15 で未投入とする。
   - W-1 の Status が成功、Reason 0、Checks 0x3F。
   - RPTR / WPTR / shadow 3095、data[29] = 0xB10003E7、`CP_RB_CNTL` 0x20B、MASK 0。
   - ring が W-1 の最後の規則と一致する。
   - RB_CCU_CNTL を CPU から読んで 0x10000000（CcuBefore）。
2. band の map と退避は T-1 と同じ。W-1 の復元の後の band を改めて退避する。
3. 準備：IB10S / PA / PB / TA / TB / E と SEL0..11 を書く。data[30..44] は 0xFFFFFFFF にする。どれも読み返して照合する。
4. ring packet を位置 3095..3271 に書き、バリアを置いて読み返し、WPTR = 3272 を書く。
5. data[42] == 0xCAFE001A かつ RPTR == WPTR == shadow == 3272、RBBM / CX_BUSY が idle になるまで待つ。
   - 上限は 100 ms（Reason 16）。
   - 待つ間に RPTR ≥ 4096 を見たら Reason 18。
6. 判定し、**5 秒保持**してから復元する。
   - 復元と照合は D-1 と同じ。
   - 途中で止まった場合も、band を map できていれば必ず復元する。
- breadcrumb は 0x1E00 番台。保持は 0x1E30、復元は 0x1E31 / 32。

**判定（Checks）：**
- bit0：前段の条件すべて（W-1 成功、ring の状態、CcuBefore 0x10000000）。
- bit1：完了の条件すべて。
  - data[42] = 0xCAFE001A、data[30+k] = 0xB2000000｜k（k = 0..11）、data[43] / [44] = 0xB2000100 / 0xB2000101。
  - RPTR / WPTR / shadow 3272、idle、IB1 の残り 0、エラー割り込みなし。
  - RB_CCU_CNTL を CPU から読んで 0x10000000（CcuAfter。IB10E が最後まで走った証拠）。
- bit2：ring とその外のメモリがすべて期待どおり。
  - ring の 4096 語が、W-1 の規則の 3095..3271 を M-1 の ring packet で置き換えたものと一致する。
  - ring の外の 16 KB が、退避値に M-1 で書いた IB と data を足したものと一致する。
- bit3：正方形が両パリティとも 12800 画素すべて T-1 の texel と完全に一致する。
- bit4：画面の残りがすべて期待どおり。
  - パス A の clear の範囲（22016 画素）がすべて 0xFF2E5A8C。
  - パス B の箱の残り（19968 画素）がすべて退避値。
  - それ以外の band（パス A の列 400..671 の外、パス B の正方形の外すべて、上下の 8 行）が退避値。
- bit5：復元後の band が退避値と完全に一致する。
- 期待値は **0x3F**。

**probe：** `EpiGpuProbe2` の bit6 を M-1 とする。
- M-1 は bit0..5 を必要とする。実行値は Probe 0xBFFFFE80 + Probe2 **127**。
- 許す組み合わせは Probe2 ∈ {0, 1, 3, 7, 15, 31, 63, 127} だけで、それ以外は status 6。
- 127 でも、W-1 のために CP_RB_CNTL は 0x20B のまま進む。

**診断 `GpuGmuM1`（REG_BINARY、ABI は実装側で固定）：**
- `Cp`（G2 形式）、`WChecks`、`WReason`、`CcuBefore`、`CcuAfter`、`RbCntlLive`。
- `TileData[12]`（data[30..41]）、`FlushData[2]`（data[43..44]）、`Data42`、`TilesDone`（data[30+k] が先頭から何枚続けて正しいか）。
- 時間：`WaitUs`、`ElapsedMs`。
- ring：`RingBad`、`RingFirst`、`RingValue`、`RingExpected`、`OutsideRingBad`、`OutsideRingFirst`、`OutsideRingOld`、`OutsideRingNew`。
- 画素：
  - `SqGood[2]`、`SqBad`、`SqFirst`、`SqValue`、`SqExpected`。
  - `ClearGood`、`ClearBad`、`ClearFirst`、`ClearValue`。
  - `BoxGood`（パス B の箱の残り）、`BoxBad`、`BoxFirst`、`BoxValue`、`BoxOld`。
  - `OutsideChanged`、`OutsideFirst`、`OutsideOld`、`OutsideNew`。
  - `TileBad[12]`：画素の不一致を (パリティ, tx, ty) ごとに数える。
  - `Sample[24]`：T-1 の 10 点に、パス A の clear 範囲の 2 点（列 404 と 668 付近）を足した 12 点 × 2 パリティ。
- レジスタと状態：`CpInterrupt`、`CpProtect`、`CpStatus1`、`IbBaseLow / High`、`IbRemaining`、`GlobalStatus[2]`、`GlobalBefore[4]`、`GlobalAfter[4]`、`MaskBefore / After`。
- `ScanCount / ScanFirst / ScanDwords`：W-1 と同じ走査。除外に `[0x5B80, 0x5EC0)`、`[0x7078, 0x70B4)`、`[0x7840, 0x7B40)` を加える。
- 後始末：`RestoreMismatch`、`RestoreFirst`、`HoldMs`、`Checks`、`Prepared`、`BackupStatus`、`HoldStatus`、`RestoreStatus`。

**危険と対策：**
- **GMEM や CCU の設定が違って GPU が止まる場合：**
  - 100 ms の上限で止め、data[30..41] でどの tile まで進んだかを見る。
  - band の復元と GX の後始末は通常どおり行う。
  - RB_CCU_CNTL が 0x3C400000 のまま残ると、後の sysmem 描画が壊れる。CcuAfter を記録し、次の実行の前の再起動で必ず初期化されることに頼る（GX-on の前は毎回再起動する決まり）。
- **clear 色の packing が違う場合：** パス A の clear 範囲が別の値になる。ClearValue でわかり、Checks の bit4 だけが落ちる。
- **store が 16×4 より大きい単位で書く場合：** OutsideChanged でわかる。blit scissor は band の中に収まっているので、band の外は壊れない。
- **時間：** 1 回の投入で 12 tile、全体で数 ms の見込み。保持を足して約 5 秒。

**生成器：** scratchpad の `tools/m1ib.py`。次を出力する。
- IB と SEL と ring packet。
- tile の格子。
- 期待する画素数（正方形 12800、clear 22016、箱の残り 19968、tile ごとの正方形の画素数）。
- CP_PROTECT の確認（43 レジスタ、該当なし）。

**この後：** 1（回る textured quad）に進む。sysmem で描くか GMEM で描くかは、M-1 の結果を見て決める。

#### 9.21.54 M-1 の実装

Probe2 bit6 を実装した。許す値は `{0,1,3,7,15,31,63,127}`。M-1 は `Probe=0xBFFFFE80, Probe2=127` で、W-1 の復元が成功したあと、同じ OOB の解除前に実行する。従来の 0..63 の処理は変えず、127 も G-1 から RB_CNTL=0x20B を使う。起動 API では M-1 指定時に W-1 を必須にした。

前段の Status / Reason / Checks と、RPTR / WPTR / shadow=3095、data[29]=0xB10003E7、RB_CNTL=0x20B、MASK=0、CCU=0x10000000 を確かめる。ring 4096 語、T-1 の IB9 / shader / VB / descriptor / sampler / texture、および今回使う空き領域も照合する。条件を満たさなければ投入しない。

コマンド表は `epi_gmu_m1_table.inc` の読み取り専用定数にした。6 個の IB と 12 個の SEL は合計 355 dw、ring packet は 177 dw。T-1 の shader / texture は書き換えない。data[30..44] を FFFFFFFF にして、IB と ring を読み返したあと、WPTR を 3095 から 3272 へ進める。AHB fenced write の再送は同じ WPTR に限り、2 ms / 200 回を上限とする。再送の前にも RPTR、shadow、MASK、エラー割り込みを確認する。

完了は最終 TS、RPTR / WPTR / shadow、RBBM / CX_BUSY の idle、IB remaining=0 を最大 100 ms 待つ。native RPTR または shadow が 4096 以上なら Reason 18 とし、以後の WPTR 投入と GX 診断読み取りを止める。tile の TS は停止後にも shared RAM から読み、先頭から連続して完了した数を TilesDone に残す。CCU は切替前後とも CPU から読むだけで、失敗時に CPU から戻す書き込みは加えていない。

画面の帯と ring 外 16 KB を 0x124000 バイトの非ページプールに退避する。trace は既存の GMU_BOOT_TRACES プールに収め、値返しの一時コピーを作らない。画素は浮動小数を使わず判定し、偶数行の clear 22016 画素、両パリティの正方形各 12800 画素、奇数行の箱の残り 19968 画素と、それ以外の帯を別々に調べる。転送・診断が通れば判定値が違っても 5 秒表示する。転送・診断で失敗した場合は保持を飛ばす。退避が成功していれば、breadcrumb や GX 確認の失敗でも帯の復元・照合・解放を必ず行う。既存の slumber / reset / rpmh_stop / idle 確認 / KeepCx の扱いは維持する。

**GpuGmuM1（REG_BINARY、600 B / 150 dw）**：ULONG または NTSTATUS を次の順で置く。Cp は既存 G-2 形式 140 B。

```
Cp,
WChecks, WReason, CcuBefore, CcuAfter, RbCntlLive,
TileData[12], FlushData[2], Data42, TilesDone, WaitUs, ElapsedMs,
RingBad, RingFirst, RingValue, RingExpected,
OutsideRingBad, OutsideRingFirst, OutsideRingOld, OutsideRingNew,
SqGood[2], SqBad, SqFirst, SqValue, SqExpected,
ClearGood, ClearBad, ClearFirst, ClearValue,
BoxGood, BoxBad, BoxFirst, BoxValue, BoxOld,
OutsideChanged, OutsideFirst, OutsideOld, OutsideNew,
TileBad[12], Sample[24],
CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining,
GlobalStatus[2], GlobalBefore[4], GlobalAfter[4], MaskBefore, MaskAfter,
ScanCount, ScanFirst, ScanDwords,
RestoreMismatch, RestoreFirst, HoldMs, Checks, Prepared,
BackupStatus, HoldStatus, RestoreStatus
```

TileData / TileBad の順は A → B、それぞれ `(3,0),(4,0),(5,0),(3,1),(4,1),(5,1)`。TileBad は、パス B の x+8 を含めて該当 tile 内の画素不一致を数える。Sample は T-1 の 10 点に `(404,2),(668,125)` を足し、各点の偶数行・奇数行の順に並べる。座標は `(画面列, view 行)`。RingFirst は DWORD index、OutsideRingFirst / ScanFirst は allocation 先頭からのバイト数、画素の First と RestoreFirst は帯の先頭からのバイト数。未読値・未検出位置は FFFFFFFF、未実行 status は NOT_FOUND。TilesDone / HoldMs / Checks / Prepared は初期値 0。

Checks の bit0..5 は §9.21.53 のとおり。bit2 は ring 全 4096 語と ring 外全 16 KB を調べ、今回の IB / SEL / data だけを新しい期待値にする。走査の除外に `[5B80,5EC0)`, `[7078,70B4)`, `[7840,7B40)` を加え、ScanDwords は 1182。Global fault は従来と同じ読み取り専用 API で前後に記録する。診断は保持前に保存・flush し、cleanup と keep の両方で最終値を保存する。

| breadcrumb | 内容 |
|---|---|
| 0x1E00 / 01 | map、前段と CCU の確認 |
| 0x1E02 / 08 | global fault、帯と ring 外の退避 |
| 0x1E03 / 04 | IB・SEL・data・ring の準備、WPTR 投入と上限付き待機 |
| 0x1E10..1B | CP / RBBM / MASK の診断 |
| 0x1E20 / 1C | global fault、CcuAfter |
| 0x1E30 | 診断保存・flush と 5 秒保持 |
| 0x1E31 / 32 | 帯の復元、復元照合 |

Reason は 8=前段失敗、12=前提・メモリ不一致、15=MASK 非ゼロ、13=準備・結果・復元不一致、16=100 ms timeout、18=RPTR / shadow が 4096 以上。10=2 ms AHB timeout、14=エラー割り込み、11=hang、5=map / pool、6=breadcrumb / 診断保存 / flush / hold の失敗も従来どおり。後続の診断失敗で先行する失敗理由を上書きしない。最終 GpuGmuStatus は CP 段の失敗なら 15、既存 teardown の安全確認が通らなければ 8 / KeepCx を優先する。

机上試験用 shim に、IB の呼び出しとレジスタ・BLIT / draw / TS の順を読むソフトウェア tile の応答モデルを追加した。成功、clear / load / store の欠落、途中 tile での停止、TS 不一致、ring / resource / 画素の破損、AHB 再送、RPTR 範囲外、割り込み、保存・map・pool・復元の失敗を試験ケースに追加した。このモデルは実機の GMEM / CCU の動作を保証しない。

静的照合で、文書の 7 つの表（6 IB と SEL0）の値、全 packet の境界・parity、43 レジスタの CP_PROTECT 範囲外、355 / 177 dw、WPTR 3272、ABI 600 B、画素数と走査語数を確認した。ホスト試験、ビルド、署名、配置、実機実行、版番号の変更、commit は行っていない。

#### 9.21.55 M-1 の実機結果（v79、成功）

DriverVer 20.0.2.79 で、Probe 0xBFFFFE80 + Probe2 **127** を指定して実行した（再起動直後、v34-akat）。GpuProbeStatus 0、GpuGmuStatus 0、breadcrumb は最後に 0xFFFF、デバイスは正常。stack は 0x11F60 / 0x11428 で、余裕はこれまでと同じ。

**判定：** Checks **0x3F**、Reason 0。前段の W-1 も WChecks 0x3F。

| 項目 | 結果 |
|---|---|
| RB_CCU_CNTL | 前 0x10000000、後 0x10000000（GMEM 用の 0x3C400000 から sysmem に戻った） |
| CP_RB_CNTL | 0x20B（W-1 のまま） |
| tile ごとの TS | data[30..41] = B2000000..B200000B、TilesDone 12 |
| setup の flush TS | data[43] / [44] = B2000100 / B2000101 |
| ring の CACHE_FLUSH_TS | data[42] = CAFE001A |
| RPTR / WPTR / shadow | すべて 3272（0xCC8）。WPTR の書き込み 1 回、待ちの poll 1 回 |
| 時間 | WaitUs 0、ElapsedMs 0（1 tick 未満で完了） |
| ring と ring の外 | RingBad 0、OutsideRingBad 0 |
| 走査 | ScanCount 0（1182 語） |
| 正方形 | SqGood 12800 / 12800（両パリティ）。標本は T-1 と同じ texel |
| clear | ClearGood 22016。標本は偶数行が FF2E5A8C、奇数行が 0（退避値） |
| 箱の残り | BoxGood 19968、OutsideChanged 0、TileBad はすべて 0 |
| IB / 割り込み | IbBaseLow 0x70015E40（IB10E の終わり）、IbRemaining 0。エラー割り込み、protect、fault はなし |
| SMMU | Fsr 0x400 / Fsynr 0xF001B は T-1 以前からの古い値で、M-1 では増えていない |
| 後始末 | HoldMs 5000、RestoreMismatch 0、Backup / Hold / Restore の status はすべて 0 |

**わかったこと：**
- GMEM への clear（RB_BLIT_INFO 0xF2）、GMEM での描画、sysmem への store（0）、sysmem からの load（3）が、12 tile・2 pass のすべてで期待どおりに働いた。pass B の結果は、pass A の store の後の load から作られているので、load と store の往復も確かめられた。
- blit scissor（x400..671 と x416..687）の外は 1 画素も変わらなかった。clear の偶数行と奇数行の違いは、仕様どおりの band のパリティによるものである。
- RB_CCU_CNTL の GMEM 用の値（ccu_offset_gmem 0x78000、QUARTER）と、bin 128×64 の設定は正しかった。
- 最後のレジスタ状態は sysmem 用に戻っており、後の段階は W-1 と同じ sysmem の前提で続けられる。

**後の段階の前提（M-1 の後）：**
- ring は W-1 の規則のままで、dword 3095..3271 だけが M-1 の packet（177 語）に置き換わっている。WPTR / RPTR / shadow は 3272。
- data[30..44] は上の値。RB_CCU_CNTL 0x10000000、RB_RENDER_CNTL 0、bin の設定は sysmem 用の値。

**この後：** 1（回る textured quad）の仕様を書く。

#### 9.21.56 Q-1 の提案：texture を貼った正方形を回す（文章仕様）

A-1 の回転（毎フレームの頂点更新と fence 待ち）と、T-1 の texture 描画（TEX_PREFETCH_SAM と `(sy)end` の FS）を組み合わせる。M-1 の後に、texture を貼った正方形を 1 周（121 フレーム）回す。描くのは sysmem で、D-1 以来の band と 2 パス方式を使う。

この段階で新しく確かめることは次の 4 つである。

- **GMEM の後の sysmem 描画：** M-1 の後始末（IB10E）が state を正しく戻したかどうかは、まだ描画で確かめていない。Q-1 は M-1 の直後の最初の sysmem 描画になる。
- **回転した texture：** NEAREST で sample した texel が、どの角度でも正方形の中に収まる。
- **背景も同じ shader で描く：** texture に背景色の texel を 1 列足し、背景の三角形はその texel を指す。1 回の draw で、背景と正方形を描く。
- **ring の折り返しの中の連続投入：** 毎フレームの投入の途中で ring が折り返す。W-1 は同じ IB を呼ぶだけだったが、Q-1 は投入のたびに VB を書き換える。

GMEM ではなく sysmem で描くのは、変える点を減らすためである。M-1 の 12 tile を毎フレーム繰り返すと、1 フレーム 177 dw になり、失敗したときの原因の切り分けが難しくなる。GMEM での連続描画は、Q-1 が通った後の別の段階で扱う。

**前提の事実：**
- 描画の state は T-1 の IB9 と同じものを使う。IB11 は IB9 と同じ形で、次の点だけが違う。
  - texture 記述子（TEX_CONST2、9×8）。
  - VB の場所、大きさ（12 頂点）、頂点数。
  - PC_CCU_FLUSH_COLOR_TS を書く data の場所。
- FS4、TEX_SAMP、境界色表は T-1 のものを、書き換えずに使う。
- IB11 は毎フレーム、state の部分（群 S）から書き直す。M-1 の後の state に頼らないためで、W-1 が IB9 を 1000 回呼んだのと同じやり方である。
- 回転の表は A-1 の `GmuA1Table[120][12]`（3° 刻み、`epi_gmu_a1_table.inc`）をそのまま使う。生成器は、自分で計算した表がこの .inc と同じであることを確かめている。
- VB の 1 頂点は T-1 と同じ `x, v, 0, 1.0, s, t, 0, 1.0`。varying var0 は texel 座標で、`UNNORM_COORDS` なので texel 単位になる。
- M-1 の後の状態：
  - RPTR / WPTR / shadow は 3272、`CP_RB_CNTL` は 0x20B（16 KB の ring）。
  - RB_CCU_CNTL 0x10000000、RB_RENDER_CNTL 0。bin の設定は sysmem 用の値。
  - ring は W-1 の規則のままで、dword 3095..3271 だけが M-1 の packet。

**texture 2**（0x70017E00、8 行 × 64 B）：
- 列 0..7 は T-1 の texel と同じ値：`0xFF000000 | (32i+16)<<16 | (32j+16)<<8 | ((i+j)&1 ? 0xC0 : 0x40)`。
- 列 8 は背景色 **0xFF202020**（A-1 の背景と同じ）。
- 列 9..15 は詰め物 0xFFFF00FF。
- 1 行目は ``FF101040 FF3010C0 FF501040 FF7010C0 FF901040 FFB010C0 FFD01040 FFF010C0 FF202020` と、詰め物 7 語`。
- TEX_CONST2（0x70016E00）は ``0C006880 00040009 20002000 0 70017E00 0` と、残り 10 dw は 0`。T-1 の記述子と違うのは、word1 の WIDTH（8 → 9）と word4 の BASE だけである。
- 背景の頂点は、6 つとも s = 8.5（0x41080000）、t = 0.5（0x3F000000）にする。補間しても値は 8.5 前後のままなので、NEAREST で必ず texel (8, 0) になる。
- 正方形の内側の画素は s / t が 0..8 の範囲にあるので、列 8 の背景色は出ない。回転中は、辺の上の画素の補間がわずかに 8 を超えて背景色になることがあるが、見た目の問題だけで、判定には使わない。

**配置**（どれも ring の外。M-1 の走査で除外していなかった範囲だけを使う。生成器で、既存の使用範囲と重ならないことを確かめた）：

| 項目 | 場所 | 内容 |
|---|---|---|
| IB11 | 0x70017C40（107 dw、32 packet） | 下表 |
| TEX_CONST2 | 0x70016E00（16 dw、64 B 境界） | 上の値 |
| texture 2 | 0x70017E00..0x70018000（512 B） | 上の texel |
| VB E | 0x70017100（96 dw = 12 頂点 × 32 B） | パス A。dw 0..47 は背景（固定）、dw 48..95 は正方形（毎フレーム書き換える） |
| VB F | 0x70017280（96 dw） | パス B。VB E の x を +8 したもの |
| data[45] / [46] | 0x700170B4 / B8 | パス A / B の PC_CCU_FLUSH_COLOR_TS：0xCAFE001B / 0xCAFE001C（毎フレーム同じ値） |
| data[47] | 0x700170BC | フレームの fence：`0xA2000000 | f` |

- 背景の頂点（パス A）は、(412, 0)(668, 0)(668, 128) と (412, 0)(668, 128)(412, 128)。パス B は x を +8 する。
- 正方形の 6 頂点は、隅 0, 1, 2, 0, 2, 3 の順。
  - x / v は表 `GmuA1Table[f % 120]` の隅 k の値（パス A は xA、パス B は xB）。
  - s / t は隅 0..3 の順に (0, 0)、(8, 0)、(8, 8)、(0, 8) で、どの角度でも同じ。
- フレーム 0 の VB E の正方形は、T-1 の VB C と同じ値になる（隅 0 は `43E60000 41C00000 0 3F800000 0 0 0 3F800000`）。

**IB11**（0x70017C40）：

| # | 群 | dw | packet | header | 値 | 内容 |
|---|---|---|---|---|---|---|
| 1 | S | 0 | pkt7 0x46 ×1 | 0x70460001 | 0x31 | CP_EVENT_WRITE CACHE_INVALIDATE (VB is rewritten by the CPU every frame) |
| 2 | S | 2 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 3 | S | 3 | pkt4 0xBB08 ×1 | 0x40BB0801 | 0xBF | HLSQ_INVALIDATE_CMD |
| 4 | S | 5 | pkt4 0xAB04 ×2 | 0x48AB0402 | 0x20300、1 | SP_FS_CONFIG (ENABLED, NTEX=1, NSAMP=1), SP_FS_INSTRLEN=1 |
| 5 | S | 8 | pkt4 0xA980 ×1 | 0x40A98001 | 0x85400100 | SP_FS_CTRL_REG0 (T-1 value) |
| 6 | S | 10 | pkt4 0xA982 ×7 | 0x48A98207 | 0、0x70016880、0、0、0、0、0 | SP_FS_OBJ_FIRST_EXEC_OFFSET, OBJ_START lo/hi (FS4), PVT_MEM_* |
| 7 | S | 18 | pkt7 0x34 ×3 | 0x70348003 | 0x720000、0x70016880、0 | CP_LOAD_STATE6_FRAG (SB6_FS_SHADER, 1 unit, FS4) |
| 8 | S | 22 | pkt4 0xB302 ×2 | 0x48B30202 | 0x70016B00、0 | SP_TP_BORDER_COLOR_BASE_ADDR (T-1 zeroed table) |
| 9 | S | 25 | pkt4 0xB180 ×2 | 0x40B18002 | 0x70016B00、0 | SP_PS_TP_BORDER_COLOR_BASE_ADDR |
| 10 | S | 28 | pkt7 0x34 ×3 | 0x70348003 | 0x520000、0x70016AC0、0 | CP_LOAD_STATE6_FRAG (sampler, T-1 TEX_SAMP) |
| 11 | S | 32 | pkt4 0xA9E0 ×2 | 0x40A9E002 | 0x70016AC0、0 | SP_FS_TEX_SAMP lo/hi |
| 12 | S | 35 | pkt7 0x34 ×3 | 0x70348003 | 0x524000、0x70016E00、0 | CP_LOAD_STATE6_FRAG (texture, TEX_CONST2: 9x8) |
| 13 | S | 39 | pkt4 0xA9E4 ×2 | 0x48A9E402 | 0x70016E00、0 | SP_FS_TEX_CONST lo/hi |
| 14 | S | 42 | pkt4 0xA9A7 ×1 | 0x40A9A701 | 1 | SP_FS_TEX_COUNT |
| 15 | S | 44 | pkt4 0xA99E ×2 | 0x40A99E02 | 1、0x23C40000 | SP_FS_PREFETCH_CNTL, SP_FS_PREFETCH_CMD[0] |
| 16 | S | 47 | pkt4 0xA9A3 ×1 | 0x48A9A301 | 0 | SP_FS_BINDLESS_PREFETCH_CMD[0] |
| 17 | A | 49 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x19C、0x7F029B | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 18 | A | 52 | pkt4 0x840A ×2 | 0x48840A02 | 0x19C、0x7F029B | GRAS_2D_RESOLVE_CNTL_1/2 |
| 19 | A | 55 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x19C、0x7F029B | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 20 | A | 58 | pkt4 0xA010 ×4 | 0x40A01004 | 0x70017100、0、0x180、0x20 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 21 | A | 63 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71008A00、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 22 | A | 68 | pkt7 0x38 ×3 | 0x70388003 | 0x84、1、0xC | CP_DRAW_INDX_OFFSET (TRILIST, AUTO_INDEX, 1 instance, 12 vertices) |
| 23 | A | 72 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x700170B4、0、0xCAFE001B | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[45] |
| 24 | A | 77 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |
| 25 | B | 78 | pkt4 0x80F0 ×2 | 0x4080F002 | 0x1A4、0x7F02A3 | GRAS_SC_WINDOW_SCISSOR_TL/BR |
| 26 | B | 81 | pkt4 0x840A ×2 | 0x48840A02 | 0x1A4、0x7F02A3 | GRAS_2D_RESOLVE_CNTL_1/2 |
| 27 | B | 84 | pkt4 0x80B0 ×2 | 0x4880B002 | 0x1A4、0x7F02A3 | GRAS_SC_SCREEN_SCISSOR_TL/BR[0] |
| 28 | B | 87 | pkt4 0xA010 ×4 | 0x40A01004 | 0x70017280、0、0x180、0x20 | VFD_FETCH[0] BASE lo/hi, SIZE, STRIDE |
| 29 | B | 92 | pkt4 0x8823 ×4 | 0x40882304 | 0x87、0、0x71009AC0、0 | RB_MRT[0] PITCH, ARRAY_PITCH, BASE lo/hi |
| 30 | B | 97 | pkt7 0x38 ×3 | 0x70388003 | 0x84、1、0xC | CP_DRAW_INDX_OFFSET (TRILIST, AUTO_INDEX, 1 instance, 12 vertices) |
| 31 | B | 101 | pkt7 0x46 ×4 | 0x70460004 | 0x1D、0x700170B8、0、0xCAFE001C | CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS -> data[46] |
| 32 | B | 106 | pkt7 0x26 ×0 | 0x70268000 | — | CP_WAIT_FOR_IDLE |

- 32 packet の register はすべて、`prot.py` で CP_PROTECT の範囲外であることを確かめた（37 レジスタ）。
- フレーム f の ring packet は `70BF8003 70017C40 00000000 0000006B 70460004 00000004 700170BC 00000000 (0xA2000000|f)`。IB11 を呼び、CACHE_FLUSH_TS で data[47] に f を書く。

**投入の分け方（121 フレーム、1 フレーム 1 投入）：**
- フレーム f の j 語目（j = 0..8）は、ring dword `(3272 + 9f + j) mod 4096` に書く。投入後の WPTR は `(3272 + 9(f+1)) mod 4096`。

| フレーム | ring dword | 投入後の WPTR | 備考 |
|---|---|---|---|
| 0 | 3272..3280 | 3281 | |
| 90 | 4082..4090 | 4091 | |
| **91** | **4091..4095、0..3** | **4** | **5 語が末尾、4 語が先頭にまたがる**（折り返し） |
| 92 | 4..12 | 13 | |
| 120 | 256..264 | **265** | 最後（角度 0 に戻る） |

- 書く dword の総数は 1089 で、通算位置は 3272 → 4361。ring を 1 回折り返す。WPTR がちょうど 0 になるフレームはない。
- 最後の data[47] は **0xA2000078**。

**手順（M-1 の復元の後、OOB 解除前）：**
1. 前段：次がすべて成り立つことを確かめる。不成立なら Reason 8 / 12 / 15 で未投入とする。
   - M-1 の Status が成功、Reason 0、Checks 0x3F。
   - RPTR / WPTR / shadow 3272、data[42] = 0xCAFE001A、`CP_RB_CNTL` 0x20B、MASK 0。
   - RB_CCU_CNTL を CPU から読んで 0x10000000。
   - ring が M-1 の後の規則と一致する。
   - **Q-1 の置き場所（0x6E00..0x6E40、0x70B4..0x70C0、0x7100..0x7400、0x7C40..0x8000）がすべて 0。**
2. band の map と退避は T-1 と同じ。M-1 の復元後の band を改めて退避する。
3. ring の外の 16 KB を pool に退避して、後で比べる。
4. 準備：IB11、TEX_CONST2、texture 2、VB E / F（背景 + 角度 0 の正方形）を書く。data[45..47] は 0xFFFFFFFF にする。どれも読み返して照合する。
5. フレーム f = 0..120 について、次を繰り返す。
   1. f > 0 なら、VB E / F の dw 48..95 に表 `f % 120` の正方形を書く。書き換えるのは x / v だけで、s / t / 0 / 1.0 は固定。
   2. バリアを置き、上の位置に packet を 1 語ずつ書き（mod 4096）、読み返して、もう一度バリアを置く。WPTR を書く。
   3. data[47] == `0xA2000000|f`、かつ RPTR == WPTR == shadow == 投入後の位置になるまで待つ。
      - 1 回の上限は 100 ms（Reason 16）。超えたら VB を書き換えずに止めて、復元に進む。
      - 待つ間に RPTR ≥ 4096 を一度でも読んだら、すぐに止める（Reason 18）。
      - 0 は正当な RPTR の値である。0 を「未設定」の目印に使ってはいけない。
   4. 待ちが済んだら、`KeDelayExecutionThread` で 16 ms 待つ（A-1 と同じ。実際は約 31 ms になる）。
   - 16 フレームごとに breadcrumb `0x1F40 + f/16` を書く。
6. 最後のフレームの後で判定し、**2 秒保持**してから復元する。保持中の画面は、角度 0 の正方形が止まった状態（T-1 と同じ絵で、背景が暗い灰色）になる。回っている間に動画を撮る。
7. 復元と照合は D-1 と同じ。途中で止まった場合も、band を map できていれば必ず復元する。

**ring の最後の内容：**
- dword 3272..4095 と 0..264 は Q-1 の packet の語（位置 p にはその位置を最後に書いたフレームの語）。
- それ以外（265..3271）は M-1 の後の規則のまま。M-1 の packet（3095..3271）は残る。
- 実装は、この規則で期待値を計算して 4096 語を照合する。

**最後のフレーム（角度 0）の期待画像（整数だけで計算）：**
- 各パリティ（偶数行・奇数行）を次の 2 つに分ける。辺は整数座標で、画素中心は .5 なので、辺の上の画素はない。
  - **正方形：** `460 ≤ 列 ≤ 619` かつ `24 ≤ v ≤ 103` の **12800** 画素。期待値は `texel((列−460)/20, (v−24)/10)` で、許容 **0**（T-1 と同じ）。
  - **背景：** 箱（列 412..667、v 0..127）のうち正方形の外の **19968** 画素。期待値は **0xFF202020**（許容 0）。
- 箱の外の band は、退避値と同じであること。
- 標本は T-1 と同じ 10 点（偶数行・奇数行の両方）。最後の 2 点は背景になる。

| 列 | v | 行 | 期待値 |
|---|---|---|---|
| 470 | 29 | 1130 | 0xFF101040 |
| 610 | 29 | 1130 | 0xFFF010C0 |
| 610 | 99 | 1270 | 0xFFF0F040 |
| 470 | 99 | 1270 | 0xFF10F0C0 |
| 530 | 59 | 1190 | 0xFF707040 |
| 550 | 74 | 1220 | 0xFF90B0C0 |
| 479 | 33 | 1138 | 0xFF101040（texel 境界の直前） |
| 480 | 34 | 1140 | 0xFF303040（texel 境界の直後） |
| 414 | 2 | 1076 | 0xFF202020（背景） |
| 665 | 125 | 1322 | 0xFF202020（背景） |

**probe：** `EpiGpuProbe2` の bit7 を Q-1 とする。
- Q-1 は bit0..6 を必要とする。実行値は Probe 0xBFFFFE80 + Probe2 **255**。
- 許す組み合わせは Probe2 ∈ {0, 1, 3, 7, 15, 31, 63, 127, 255} だけで、それ以外は status 6。

**判定（Checks）：**
- bit0：前段の条件すべて（M-1 成功、ring の状態、RB_CCU_CNTL、Q-1 の置き場所が 0）。
- bit1：121 フレームすべてが順に fence された。
  - data[47] の最終値が 0xA2000078。
  - フレーム 91 で packet がまたがり、その完了時に RPTR = 4 だった（WrapCount 1、StraddleFrame 91）。
  - 最後に RPTR / WPTR / shadow 265、idle、IB1 の残り 0、エラー割り込みなし。
- bit2：メモリがすべて期待どおり。
  - data[45] = 0xCAFE001B、data[46] = 0xCAFE001C。
  - ring の 4096 語が上の規則と完全に一致する。
  - ring の外の 16 KB が、退避値に Q-1 で書いた内容（IB11、TEX_CONST2、texture 2、角度 0 の VB E / F、data[45..47]）を足したものと一致する。
- bit3：正方形が両パリティとも 12800 画素すべて期待値と完全に一致する。
- bit4：背景が両パリティとも 19968 画素すべて 0xFF202020 で、箱の外の band も退避値と同じ。
- bit5：復元後の band が退避値と完全に一致する。
- 期待値は **0x3F**。

**診断 `GpuGmuQ1`（REG_BINARY、ABI は実装側で固定）：**
- `Cp`（G2 形式）、`MChecks`、`MReason`、`CcuLive`、`RbCntlLive`、`PlaceBad`（置き場所が 0 でなかった語の数）、`PlaceFirst`。
- 照合：`IbBadCount / IbFirstBad / IbBadValue`、`DescBad`（TEX_CONST2 / texture 2 / VB の読み返しの不一致数）。
- フレーム：`FramesDone`（期待値 121）、`FailFrame`、`FailData47`、`FailRptr`、`FailWptr`、`MaxRptrSeen`、`WrapCount`（期待値 1）、`StraddleFrame`（91）、`StraddleRptr`（4）、`WptrWrites`。
- 時間：`FenceMaxUs`、`FenceTotalUs`、`ElapsedMs`（フレーム 0 の投入から最後の fence まで、`KeQueryInterruptTime`）。
- ring：`RingBad`、`RingFirst`、`RingValue`、`RingExpected`、`OutsideRingBad`、`OutsideRingFirst`、`OutsideRingOld`、`OutsideRingNew`。
- 画素：
  - `SqGood[2]`、`SqBad`、`SqFirst`、`SqValue`、`SqExpected`、`TexelBad[2]`（T-1 と同じ bit 表）、`SqZero`、`SqPad`。
  - `SqBg`：正方形の中で 0xFF202020 だった画素の数。texture の WIDTH や s の向きの誤りの目印にする。
  - `BgGood[2]`、`BgBad`、`BgFirst`、`BgValue`。
  - `OutsideChanged`、`OutsideFirst`、`OutsideOld`、`OutsideNew`。
  - `Sample[20]`（上の 10 点 × 2 パリティ）。
- レジスタと状態：`DataAfter[3]`（data[45..47]）、`CpInterrupt`、`CpProtect`、`CpStatus1`、`IbBaseLow / High`、`IbRemaining`、`GlobalStatus[2]`、`GlobalBefore[4]`、`GlobalAfter[4]`、`MaskBefore / After`。
- `ScanCount / ScanFirst / ScanDwords`：M-1 と同じ走査。除外に `[0x6E00, 0x6E40)`、`[0x70B4, 0x70C0)`、`[0x7100, 0x7400)`、`[0x7C40, 0x8000)` を加える。
- 後始末：`RestoreMismatch`、`RestoreFirst`、`HoldMs`、`Checks`、`Prepared`、`BackupStatus`、`HoldStatus`、`RestoreStatus`。
- breadcrumb は 0x1F00 番台（いまの実装では未使用）。保持は 0x1F30、復元は 0x1F31 / 32、フレームは 0x1F40 + f/16（0x1F40..0x1F47）。

**失敗したときの見分け方：**
- **フレーム 0 で止まる、または絵が出ない場合：** M-1 の後始末で、sysmem 描画に要る state が戻っていない。
  - IB10E が戻した register の一覧と、W-1 の後の値を見比べる。
  - Probe2 = 127 のまま M-1 の結果が変わらないことを確かめてから、IB10E を直す。
- **正方形の中に背景色（SqBg）が出る場合：** s が 8 以上になっている。TEX_CONST2 の WIDTH、または頂点の s / t の割り当てを見直す。
- **正方形が T-1 の絵と転置・反転している場合：** 隅と s / t の対応を直す（A-1 の隅 0 は左上）。
- **フレーム 91 で止まる場合：** 折り返しの書き方（mod 4096）か、またがった packet の待ちの条件を見直す。W-1 と同じ規則である。
- **最後のフレームで前のフレームの絵が残る場合：** IB11 の先頭の CACHE_INVALIDATE が効いていない（A-1 と同じ）。

**危険と対策：**
- **時間：** StartDevice の中の段階が増えて、合計で約 40 秒になる見込み（D-1 5、V-1 5、A-1 約 9.5、T-1 5、W-1 約 2、M-1 5、Q-1 約 4 + 2 秒）。このため、Q-1 のフレーム数は A-1 の半分（1 周）にした。start の失敗や bugcheck 0x9F の兆候が出たら、先に A-1 の FRAMES を減らす。
- **VB の書き換え：** fence を待ってから行う（A-1 と同じ）。待ちが上限を超えたら書き換えない。こうすれば、GPU が読んでいる途中の VB を CPU が書くことはない。
- **TP が読む範囲：** TEX_CONST2、texture 2、T-1 の TEX_SAMP と境界色表だけで、どれも既存の SMMU map（ring region の後半）の中にある。region は追加しない。
- **書き込み先：** これまでと同じく、scissor で箱に限られる。

**生成器：** scratchpad の `tools/q1ib.py`。次を出力する。
- IB11 の dword 一覧（`q1_ib11.txt`）。
- TEX_CONST2、texture 2、VB の値。
- 投入の位置、折り返し、ring の最後の内容の規則。
- 期待する画素数と標本。
- CP_PROTECT の確認。

**この後：** Q-1 が通れば、G0 で予定した描画の基本（三角形、varying、texture、連続投入、ring の折り返し、GMEM）がひととおり揃う。その次は、IB や VB を動的に確保するための別の SMMU region（ユーザーの担当）と、DXGK の present への接続を検討する。

#### 9.21.57 Q-1 の実装

Probe2 bit7 を実装した。許す値は `{0,1,3,7,15,31,63,127,255}`。Q-1 は `Probe=0xBFFFFE80, Probe2=255` で、M-1 の復元が成功した後、同じ OOB の解除前に続ける。起動 API でも Q-1 は M-1 を必須にした。従来の Probe2=0..127 の分岐は維持し、255 でも G-1 から RB_CNTL=0x20B を使う。

前段の Status / Reason / Checks、RPTR / WPTR / shadow=3272、data[42]、CCU=0x10000000、RB_CNTL=0x20B、MASK=0 を確認する。4096 語の ring は W-1 の最終規則に M-1 の 177 語を重ねた値と照合する。T-1 の IB9 と shared resources、表示帯の SMMU map を確認し、Q-1 が使う 4 範囲がすべて 0 であることも求める。不一致なら投入しない。

IB11 は読み取り専用の定数 107 dw とし、文書と dword 一覧の値を使用した。TEX_CONST2、texture 2、初期 VB E/F、data[45..47] を準備して読み返す。FS4、sampler、境界色表、T-1 の texture や VB は変更しない。SMMU region の追加も行わない。

121 フレームを 1 つずつ投入する。各 fence の完了後に 16 ms 待ち、次のフレームでは VB E/F の正方形の x/v だけを書き換える。背景、s/t、0/1 は固定のまま、VB 全体を照合する。各投入前に GX、MASK、native RPTR / shadow、エラー割り込みを確認する。packet の 9 語は mod 4096 で書き、バリアと読み返しを挟む。AHB fenced write の再送は同じ WPTR のみで、2 ms / 200 回を上限とする。再送前にも RPTR / shadow の範囲を確認する。

待つ条件は unique fence と RPTR / WPTR / shadow の一致で、1 フレーム 100 ms を上限とする。最終フレームでは idle / IB remaining=0 も求める。f=91 の packet は 4091..4095 と 0..3 にまたがり、その完了時の native RPTR=4 を記録する。最終 WPTR は 265、data[47] は 0xA2000078。RPTR / shadow が 4096 以上なら Reason 18 とし、それ以上の WPTR 投入と GX 診断読み取りを止める。失敗後には次の VB を書き換えない。

帯と ring 外 16 KB の退避は 0x124000 バイトの非ページプールで行う。診断は GMU_BOOT_TRACES プールに置き、値返しの一時コピーを作らない。ring 全体を最終規則と照合し、ring 外全体は退避値に Q-1 の更新だけを重ねた期待値で照合する。最終画像は正方形 12800 画素 / 背景 19968 画素をパリティごとに整数だけで判定し、許容誤差は 0。転送・診断が通れば結果の一致にかかわらず 2 秒保持し、保存・flush 後に表示する。転送・診断の失敗時は保持を飛ばす。帯の退避が済んでいれば、breadcrumb や GX 確認に失敗しても復元・照合・解放を行う。既存の slumber / reset / rpmh_stop / KeepCx の扱いは変えていない。

**GpuGmuQ1（REG_BINARY、552 B / 138 dw）**：ULONG または NTSTATUS を次の順で置く。Cp は既存 G-2 形式 140 B。

```
Cp,
MChecks, MReason, CcuLive, RbCntlLive, PlaceBad, PlaceFirst,
IbBadCount, IbFirstBad, IbBadValue, DescBad,
FramesDone, FailFrame, FailData47, FailRptr, FailWptr, MaxRptrSeen,
WrapCount, StraddleFrame, StraddleRptr, WptrWrites,
FenceMaxUs, FenceTotalUs, ElapsedMs,
RingBad, RingFirst, RingValue, RingExpected,
OutsideRingBad, OutsideRingFirst, OutsideRingOld, OutsideRingNew,
SqGood[2], SqBad, SqFirst, SqValue, SqExpected, TexelBad[2], SqZero, SqPad, SqBg,
BgGood[2], BgBad, BgFirst, BgValue,
OutsideChanged, OutsideFirst, OutsideOld, OutsideNew, Sample[20],
DataAfter[3], CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining,
GlobalStatus[2], GlobalBefore[4], GlobalAfter[4], MaskBefore, MaskAfter,
ScanCount, ScanFirst, ScanDwords,
RestoreMismatch, RestoreFirst, HoldMs, Checks, Prepared,
BackupStatus, HoldStatus, RestoreStatus
```

DataAfter は data[45..47]、SqGood / BgGood の順は偶数行・奇数行。Sample / TexelBad は T-1 と同じ順（最後の 2 標本は背景色）。Checks の bit0..5 は §9.21.56 のとおりで期待値は 0x3F。WptrWrites は Cp.WptrWrites と同じ値で、AHB の再送も含む。FramesDone と WrapCount は fence 完了後に増やす。ElapsedMs は最初の投入から最後の fence までで、最後の 16 ms pause と 2 秒保持を含めない。

RingFirst は DWORD index、IbFirstBad は IB11 内の DWORD index、PlaceFirst / OutsideRingFirst / ScanFirst は allocation 先頭からのバイト数、画素の First と RestoreFirst は帯の先頭からのバイト数。OutsideRingOld は今回の書き込みを重ねた期待値であり、更新対象では生の退避値ではない。DescBad は準備時の descriptor / texture / VB / data sentinel と、後続の VB 読み返しの不一致数を累積する。未読値・未検出位置は FFFFFFFF、未実行 status は NOT_FOUND。FramesDone / MaxRptrSeen / WrapCount / WptrWrites / FenceMaxUs / FenceTotalUs / HoldMs / Checks / Prepared は 0 から始める。RPTR=0 は通常の観測値として扱う。

走査は M-1 の除外に `[6E00,6E40)`, `[70B4,70C0)`, `[7100,7400)`, `[7C40,8000)` を加え、ScanDwords は 731。診断は保持前に保存・flush し、cleanup と keep の両方で最終値を保存する。

| breadcrumb | 内容 |
|---|---|
| 0x1F00 / 01 | map、前段と置き場所の確認 |
| 0x1F02 / 08 | global fault、帯と ring 外の退避 |
| 0x1F03 | IB・descriptor・texture・VB・data の準備と照合 |
| 0x1F40..47 | f=0,16,32,48,64,80,96,112 の進捗 |
| 0x1F10..1B / 20 | CP / RBBM / MASK、global fault の診断 |
| 0x1F30 | 診断保存・flush と 2 秒保持 |
| 0x1F31 / 32 | 帯の復元、復元照合 |

Reason は 8=前段失敗、12=前提・置き場所の不一致、15=MASK、13=準備・結果・復元不一致、16=100 ms timeout、18=RPTR / shadow 範囲外。10=2 ms AHB timeout、14=エラー割り込み、11=hang、5=map / pool、6=breadcrumb / 診断保存 / flush / hold、17=フレーム間の待機失敗も記録する。後続の診断失敗で先行する理由を上書きしない。安全に teardown が完了した CP 段の失敗は GpuGmuStatus=15、既存の teardown 確認が通らなければ 8 / KeepCx を優先する。

shim に各フレームの VB・packet・unique fence を確認する応答モデルを追加し、最終画像だけをソフトウェアで作る。成功、f=91 の停止・fence 不一致・IRQ、RPTR 範囲外、AHB 再送、準備・ring・resource・画素の不一致、前段・保存・map・pool・復元の失敗、および通常の cleanup / KeepCx の試験ケースを追加した。このモデルは回転中のラスタライズや実機の texture / cache 動作を保証しない。

静的照合で、IB11 の文書 / dword 一覧 / 生成器との一致、全 120 角度の両 VB、107 dw / 32 packet の境界と parity、37 レジスタの CP_PROTECT 範囲外を確認した。独立した逐次書き込みモデルで最終 ring 全 4096 語、f=91 の折り返し、WPTR=265、ABI=552 B、走査 731 語も照合した。ホスト試験、ビルド、署名、配置、実機実行、版番号変更、commit は行っていない。

#### 9.21.58 Q-1 の実機結果（v80、成功）

DriverVer 20.0.2.80（oem138）で、再起動の直後（v34-akat）に Probe 0xBFFFFE80 + Probe2 **255** を指定し、restart-device を 1 回実行した。

- GpuProbeStatus 0、GpuGmuStatus 0、breadcrumb は最後に 0xFFFF、デバイスは正常（CM_PROB_NONE）。
- stack は 0x11F60 / 0x11418 で、これまでとほぼ同じ。
- 前段の M-1 も Checks 0x3F、RestoreMismatch 0、CcuAfter 0x10000000。

机上試験では、試験側の 2 か所を直した（ドライバ本体は変えていない）。

- `gmu_test.cxx`：ループ変数の名前（C4456）。
- `gmu_shim.hxx`：ring の外を壊す試験の順番。最後のフレームで data[45] を壊した直後に、shim 自身が data[45..47] を書き直していたので、壊すのを data の書き込みの後に移した。

**判定：** Checks **0x3F**、Reason 0。

| 項目 | 結果 |
|---|---|
| 前段 | MChecks 0x3F、CcuLive 0x10000000、RbCntlLive 0x20B、PlaceBad 0、IbBadCount 0、DescBad 0 |
| フレーム | FramesDone **121**、FailFrame なし、WptrWrites 121 |
| 折り返し | WrapCount **1**、StraddleFrame **91**、StraddleRptr **4**、MaxRptrSeen 4095（16 KB の ring のまま） |
| RPTR / WPTR / shadow | 3272 → **265**（0x109） |
| data[45..47] | CAFE001B / CAFE001C / **A2000078** |
| 時間 | ElapsedMs **3800**（1 フレーム約 31.4 ms、A-1 と同じく 16 ms の待ちが 2 tick に切り上がる）。FenceMaxUs 0（どのフレームも 1 tick 未満） |
| ring と ring の外 | RingBad 0、OutsideRingBad 0 |
| 走査 | ScanCount 0（731 語） |
| 正方形 | SqGood 12800 / 12800、TexelBad 0、SqZero / SqPad / SqBg 0 |
| 背景 | BgGood 19968 / 19968（すべて 0xFF202020）、BgBad 0、OutsideChanged 0 |
| 標本 | 10 点すべて、偶数行・奇数行とも期待値どおり（FF101040 … FF303040、最後の 2 点は FF202020） |
| IB / 割り込み | IbBaseLow 0x70017C40、IbRemaining 0。エラー割り込み、protect、global fault はなし |
| SMMU | Fsr 0x400 / Fsynr 0xF001B は以前からの古い値で、Q-1 では増えていない |
| 後始末 | HoldMs 2000、RestoreMismatch 0、Backup / Hold / Restore の status はすべて 0 |

**わかったこと：**
- GMEM（M-1）の後でも、sysmem での描画は正しく動く。M-1 の後始末（IB10E）で、sysmem 描画に必要な state は戻っている。
- texture 2 の列 8 を背景にする方法で、背景と texture を貼った正方形を 1 回の draw で描けた。背景はちょうど 0xFF202020 になった。
- 投入のたびに VB を書き換えながら、121 フレームを ring の折り返しをまたいで順に投入できた。フレーム 91 の packet は末尾 5 語・先頭 4 語にまたがり、その完了時の RPTR は 4 だった。
- 最後のフレーム（角度 0）は T-1 と同じ絵になり、許容 0 で一致した。

**後の段階の前提（Q-1 の後）：**
- ring：dword 3272..4095 と 0..264 は Q-1 の packet、3095..3271 は M-1 の packet、それ以外は W-1 の規則のまま。
- WPTR / RPTR / shadow は 265。
- data[45..47] は上の値。

**この後：** G0 で予定した描画の基本（三角形、varying、texture、連続投入、ring の折り返し、GMEM）は、これでひととおり揃った。次の段階は別に決める。

#### 9.21.59 H-1 の提案：IB・VB・texture 用の heap region を足し、そこから動的に確保して描く（文章仕様）

これまでの段階は、IB、shader、頂点、texture、data を、ring の region（IOVA 0x70010000、32 KB）の後半に、決め打ちの場所で置いてきた。空きはもう 1 KB 程度しかない。M-1 の走査の除外表のとおり、ほとんどの範囲が使われている。

H-1 では、GPU 用の heap region を 1 つ足す。その中をソフトウェアの allocator で切り出して、IB・VB・texture を**実行時に確保・解放**する。

- 描く絵は Q-1 と同じ（texture を貼った正方形が回る）。ただし、ring の region の後半は一切使わない。
- 毎フレーム、新しい IB と VB を heap から確保する。GPU が使い終わった（fence が進んだ）ものから解放して、再利用する。
- 2 フレームまでを同時に投入した状態（in flight）にする。CPU が次のフレームを準備している間に、GPU が前のフレームを描く。これは、後の段階（GMEM の連続描画、DXGK の present）の土台になる。

**前提の事実：**
- **`EpiSmmuMap` は、SMMU を有効にする前にしか呼べない**（`epi_smmu.hxx`：「Disabled contexts only」）。
  - 動いている途中で map を足すには、TLB の無効化を含む新しい SMMU の手順が要る。
  - H-1 はこれを避ける。heap region は、ほかの region と同じく**起動前の計画（plan）の段階で足し**、確保・0 埋め・map を一緒に行う。
  - 実行時の「動的な確保」は、map 済みの heap の中を allocator が切り出すことを指す。
  - 実行時の map / unmap は、本当に必要になった段階で別に扱う（ユーザーの担当）。
- `GmuAdd` の上限は 1 region 0x40000 B（256 KB）、region の数の上限は `EPI_GMU_MAX_REGIONS` = 16。H-1 で 1 つ増える。
- 確保の方法は、ほかの region と同じで、`MmAllocateContiguousMemorySpecifyCache`（物理連続、MmNonCached、2^36 未満）の後に 0 埋めする。CPU から書いた値は、そのまま GPU から見える。
- IOVA の空き：使っている範囲は、GMU の 0x60000000 台、G-1 の 0x70000000..0x70021000、D-1 の 0x71000000..0x71120000。**0x70100000..0x70140000** はどれとも重ならない。
- 描画の state と IB の形は、Q-1 の IB11 と同じ。IB11 の 107 語のうち、ring の region のアドレスが入っているのは次の 12 語だけである（生成器で確かめた）。H-1 はこの 12 語を heap のアドレスに書き換えた複製を使う。

| IB11 の dw | 元の値 | 書き換え先 | 意味 |
|---|---|---|---|
| 12 | 0x70016880 | FS | SP_FS_OBJ_START lo |
| 20 | 0x70016880 | FS | CP_LOAD_STATE6_FRAG（FS）のアドレス |
| 23 | 0x70016B00 | BORDER | SP_TP_BORDER_COLOR_BASE_ADDR lo |
| 26 | 0x70016B00 | BORDER | SP_PS_TP_BORDER_COLOR_BASE_ADDR lo |
| 30 | 0x70016AC0 | SAMP | CP_LOAD_STATE6_FRAG（sampler）のアドレス |
| 33 | 0x70016AC0 | SAMP | SP_FS_TEX_SAMP lo |
| 37 | 0x70016E00 | TCONST | CP_LOAD_STATE6_FRAG（texture）のアドレス |
| 40 | 0x70016E00 | TCONST | SP_FS_TEX_CONST lo |
| 59 | 0x70017100 | VB | VFD_FETCH[0] BASE lo（パス A） |
| 74 | 0x700170B4 | TS + 0 | PC_CCU_FLUSH_COLOR_TS の宛先（パス A） |
| 88 | 0x70017280 | VB + 384 | VFD_FETCH[0] BASE lo（パス B） |
| 103 | 0x700170B8 | TS + 4 | PC_CCU_FLUSH_COLOR_TS の宛先（パス B） |

- 書き換える語はすべて下位 32 bit で、上位（hi）は 0 のまま。heap は 4 GB 未満にある。

**heap region（plan の段階、ユーザーの担当）：**
- IOVA **0x70100000**、大きさ **0x40000**（256 KB）、flag は READ | WRITE（PRIVILEGED なし。ring の region と同じ）。
- `EpiGpuProbe2` の bit8（H-1）が立っているときだけ、G-1 の plan の後で足す（D-1 の `GmuD1Plan` と同じ位置）。立っていなければ、region の表はいままでと 1 つも変わらない。
- 確保・0 埋め・map・後始末（unmap と解放）は、既存の region の繰り返しにそのまま乗る。External ではない。
- ほかの region と少しでも重なる場合や、region の数が上限の場合は、plan で失敗させる（EPI_GMU_E_GPU_MEMORY）。

**allocator（ハードウェアに触らないソフトウェア）：**
- 単位（granule）は 64 B で、256 KB は 4096 granule。使用中の granule は bitmap（128 ULONG）で持つ。
- `Alloc(Size, Align)`：
  - Align は 64、128、256 のどれか。
  - 大きさを 64 B 単位に切り上げ、先頭から順に、Align に揃った最初の空きを探す（first fit）。
  - 見つかれば heap 内の offset を返し、なければ失敗を返す。
  - 確保した範囲は 0 にしない（使う側が全部書く）。
- `Free(Offset, Size)`：その範囲の granule を空きに戻す。確保していない範囲や、二重の解放は検出して失敗にする（ソフトウェアの誤りの目印）。
- `Retire(Offset, Size, Fence)`：すぐには解放せず、退避の表（32 個）に「この fence 値まで GPU が進んだら解放してよい」として積む。表があふれたら失敗にする。
- `Reclaim(Completed)`：退避の表のうち、Fence ≤ Completed のものをすべて `Free` する。
- 数値：`LiveBytes`、`PeakBytes`、`HighWater`（これまでに確保した最大の終わりの offset）、`AllocCount`、`FreeCount`、`FailCount`、`ReuseCount`（以前に解放した granule を含む範囲を返した回数）。
  - `LiveBytes` / `PeakBytes` は確保中の granule の合計（揃えのための穴は含めない）。static だけなら 960。
  - `ReuseCount` のために、「一度でも `Free` された granule」の bitmap をもう 1 つ持つ。`Alloc` が返した範囲に、その bit が立った granule が 1 つでもあれば 1 増やす。
  - `Free` の誤り（確保していない granule を含む、範囲が heap の外）は `FailCount` を増やして失敗を返す。H-1 ではどれも 0 になるはずである。

- 机上試験：境界、揃え、断片化、二重解放、退避の表のあふれ、Reclaim の順序を、ホストで確かめる。

**heap の中身：**
- **始めに一度だけ確保するもの（static）：**

| 名前 | 大きさ | Align | 中身 |
|---|---|---|---|
| TS | 12 B（1 granule） | 64 | [0] パス A の TS、[1] パス B の TS、[2] フレームの fence。始めに 0xFFFFFFFF |
| FS | 128 B | 128 | FS4 と同じ（`00000000 13000000` と、残り 0） |
| SAMP | 16 B | 64 | T-1 の TEX_SAMP と同じ（`00060920 00000060 0 0`） |
| BORDER | 128 B | 128 | すべて 0 |
| TCONST | 64 B | 64 | Q-1 の TEX_CONST2 と同じ（9×8）。ただし word4 の BASE は heap の TEX のアドレス |
| TEX | 512 B | 256 | Q-1 の texture 2 と同じ（列 8 が 0xFF202020、列 9..15 が 0xFFFF00FF） |

- **フレームごとに確保するもの：**

| 名前 | 大きさ | Align | 中身 |
|---|---|---|---|
| IB | 428 B（7 granule） | 64 | IB11 の複製に、上の 12 語の書き換えをしたもの |
| VB | 768 B（12 granule） | 64 | 前半 384 B がパス A、後半 384 B がパス B。Q-1 の VB E / F と同じ形で、正方形は表 `(2f) % 120` |

- **static の確保の順と offset（first fit なので一意に決まる）：** TS、FS、SAMP、BORDER、TCONST、TEX の順に `Alloc` する。
  - TS 0x000..0x040、FS 0x080..0x100（Align 128 なので 0x040 を飛ばす）、SAMP 0x040..0x080（飛ばした穴に入る）、BORDER 0x100..0x180、TCONST 0x180..0x1C0、TEX 0x200..0x400（Align 256 なので 0x1C0..0x200 は空きのまま）。
  - IOVA は 0x70100000 + offset。TS は 0x70100000（fence は +8 の 0x70100008）、FS 0x70100080、SAMP 0x70100040、BORDER 0x70100100、TCONST 0x70100180、TEX 0x70100200。TCONST の word4 は **0x70100200**。
  - `StaticOffset[6]` の期待値は、この順で 0x000、0x080、0x040、0x100、0x180、0x200。違えば前段の失敗（Reason 13）にする。
  - フレーム 0 の IB は 0x400（0x1C0..0x200 の 1 granule には入らない）、VB は 0x5C0 になる。フレーム 1 以降は、解放の時期が GPU の速さで変わるので、offset は決め打ちにしない。
- **IB の書き換えの値：** FS / BORDER / SAMP / TCONST / TS は上の static の IOVA、dw 59 は `0x70100000 + VbOffset[f]`、dw 88 はその +384、dw 74 は TS + 0、dw 103 は TS + 4。ring packet の IB の IOVA は `0x70100000 + IbOffset[f]`。
- **VB の中身：** 前半 384 B はパス A で、Q-1 の VB E と同じ。後半 384 B はパス B で、VB F と同じ。背景の 6 頂点は s = 8.5、t = 0.5。正方形は表 `(2f) % 120` の x / v と、隅ごとの s / t。毎フレーム、96 + 96 語をすべて書く（再利用した場所には前の中身が残っているため）。
- static は 960 B、1 フレームは 1216 B。同時に生きているフレームは最大 3 つ（投入中 2、解放待ち 1）なので、使う量は揃えの詰め物を足しても 5 KB 未満である。
- TS の値は、パス A が 0xCAFE001B、パス B が 0xCAFE001C（IB11 の値のまま。書き換えるのはアドレスの 12 語だけ）。fence は `0xA3000000 | f`。

**フレーム（61 フレーム、6° 刻みで 1 周）：**
- フレーム f = 0..60 の正方形は、A-1 の表 `GmuA1Table[(2f) % 120]` を使う。最後の f = 60 は角度 0 に戻る。
- ring packet は 9 dw で、`70BF8003 (IB の IOVA) 00000000 0000006B 70460004 00000004 (TS の IOVA + 8) 00000000 (0xA3000000|f)`。
- 書く位置は ring dword `265 + 9f .. 273 + 9f`、投入後の WPTR は `265 + 9(f+1)`。最後は **814**。折り返さない（16 KB の ring のまま）。

**手順（Q-1 の復元の後、OOB 解除前）：**
1. 前段：次がすべて成り立つことを確かめる。不成立なら Reason 8 / 12 / 15 で未投入とする。
   - Q-1 の Status が成功、Reason 0、Checks 0x3F。
   - RPTR / WPTR / shadow 265、`CP_RB_CNTL` 0x20B、RB_CCU_CNTL 0x10000000、MASK 0。
   - ring が Q-1 の後の規則と一致する。
   - heap region が IOVA 0x70100000、大きさ 0x40000、flag READ | WRITE、Mapped、External でない。
   - heap の 256 KB がすべて 0（`HeapZeroBad` = 0）。
2. band の map と退避は Q-1 と同じ。Q-1 の復元後の band を改めて退避する。ring の region の後半 16 KB も退避する。
3. 準備：allocator を初期化し、static の 6 つを確保して書く。読み返して照合する。
4. フレーム f = 0..60 について、次を繰り返す。
   1. `Completed`（TS[2] が `0xA3000000|k` なら k、0xFFFFFFFF なら「まだない」）を読み、`Reclaim(Completed)` を呼ぶ。
      - 「まだない」のときは `Reclaim` を呼ばない。上位 8 bit が 0xA3 でも 0xFF でもない値を読んだら止める（Reason 13）。
      - `MaxInFlight` は、この時点の「f − Completed」（まだないなら f）の最大。手順 7 があるので、2 を超えない。
      - Completed が前回より小さくなったら止める（Reason 20、fence の逆行）。
   2. IB と VB を `Alloc` する。失敗したら止める（Reason 19、heap 不足）。確保した offset を `IbOffset[f]` / `VbOffset[f]` に記録する。
   3. VB と IB を書き、バリアを置いて読み返す。違えば Reason 13。
   4. ring packet を書き、バリアを置いて読み返し、WPTR を書く。
   5. IB と VB を `Retire(…, f)` で退避の表に積む。
   6. 書いた直後に TS[2] を一度読み、まだ f に届いていなければ `PendingAtPublish` を 1 増やす（GPU が CPU より遅れていた回数。判定には使わない）。
   7. **f ≥ 1 なら、Completed ≥ f − 1 になるまで待つ**（同時に投入中なのは最大 2 フレーム）。
      - 上限は 100 ms（Reason 16）。待つ間に RPTR ≥ 4096 を読んだら Reason 18。エラー割り込みは Reason 14。
   8. `KeDelayExecutionThread` で 16 ms 待つ。16 フレームごとに breadcrumb `0x2040 + f/16` を書く。
5. 最後に、Completed = 60、RPTR == WPTR == shadow == 814、RBBM / CX_BUSY が idle、IB1 の残り 0 になるまで待つ（上限 100 ms）。そのあと `Reclaim(60)` を呼ぶ。
6. 判定し、**2 秒保持**してから復元する。保持中の画面は、角度 0 の正方形（Q-1 の最後と同じ絵）になる。
7. 復元と照合は D-1 と同じ。途中で止まった場合も、band を map できていれば必ず復元する。
- heap の中身は復元しない。heap region は、後始末で unmap と解放をするだけである。

**判定（Checks）：**
- bit0：前段の条件すべて（Q-1 成功、ring の状態、heap region の形と 0 埋め）。
- bit1：61 フレームすべてが順に完了した。
  - TS[2] の最終値が 0xA300003C。
  - RPTR / WPTR / shadow 814、idle、IB1 の残り 0、エラー割り込みなし。
  - fence が一度も逆行していない。
  - `MaxInFlight` ≤ 2、`FramesDone` 61。
- bit2：allocator が期待どおりに動いた。
  - `FailCount` 0、`AllocCount` 128（static 6 + フレーム 122）、`FreeCount` 122。
  - 最後の `LiveBytes` が static の分だけ（960 B）。
  - `PeakBytes` ≤ 5120、`ReuseCount` ≥ 1（解放した場所を実際に使い回した）。
  - 退避の表が空。
- bit3：メモリがすべて期待どおり。
  - TS[0] = 0xCAFE001B、TS[1] = 0xCAFE001C。
  - static の 5 つ（FS、SAMP、BORDER、TCONST、TEX）が書いた値のまま。
  - heap の `HighWater` より後ろがすべて 0（GPU が heap の範囲外に書いていない）。
  - ring の 4096 語が「Q-1 の後の規則に、265..813 を H-1 の packet（記録した IB のアドレス入り）で置き換えたもの」と一致する。
    - 位置 `265 + 9f + j` の期待値は、j = 1 が `0x70100000 + IbOffset[f]`、j = 8 が `0xA3000000|f`、ほかは上の packet の固定の語。
  - ring の region の後半 16 KB が退避値と同じ（H-1 はそこを一切使わない）。
- bit4：画面が期待どおり。正方形が両パリティとも 12800 画素すべて texel と完全に一致し、背景が両パリティとも 19968 画素すべて 0xFF202020。箱の外の band も退避値と同じ。
- bit5：復元後の band が退避値と完全に一致する。
- 期待値は **0x3F**。

**probe：** `EpiGpuProbe2` の bit8 を H-1 とする。
- H-1 は bit0..7 を必要とする。実行値は Probe 0xBFFFFE80 + Probe2 **511**。
- 許す組み合わせは Probe2 ∈ {0, 1, 3, 7, 15, 31, 63, 127, 255, 511} だけで、それ以外は status 6。
- heap region は、Probe2 = 511 のときだけ plan に足す。

**診断 `GpuGmuH1`（REG_BINARY、ABI は実装側で固定）：**
- `Cp`（G2 形式）、`QChecks`、`QReason`、`CcuLive`、`RbCntlLive`。
- heap region：`RegionCount`、`HeapIova`、`HeapSize`、`HeapFlags`、`HeapPaLow / High`、`HeapMapped`、`HeapZeroBad`、`HeapZeroFirst`。
- allocator：`LiveBytes`、`PeakBytes`、`HighWater`、`AllocCount`、`FreeCount`、`FailCount`、`ReuseCount`、`RetirePending`、`StaticOffset[6]`、`IbOffsetFirst / Last`、`VbOffsetFirst / Last`、`DistinctIb`（使った IB の offset の種類の数）。
- フレーム：`FramesDone`（期待値 61）、`FailFrame`、`FailFence`、`FailRptr`、`FailWptr`、`MaxRptrSeen`、`PendingAtPublish`、`MaxInFlight`（publish の時点の f − Completed の最大）、`FenceBackwards`、`WptrWrites`。
- 時間：`WaitMaxUs`、`WaitTotalUs`、`ElapsedMs`。
- メモリ：`TsAfter[3]`、`StaticBad`、`StaticFirst`、`TailBad`、`TailFirst`（HighWater より後ろの 0 でない語）、`RingBad`、`RingFirst`、`RingValue`、`RingExpected`、`OldTailBad`、`OldTailFirst`（ring の region の後半 16 KB の変化）。
- 画素：Q-1 と同じ `SqGood[2]` / `SqBad` / `SqFirst` / `SqValue` / `SqExpected` / `TexelBad[2]` / `SqZero` / `SqPad` / `SqBg` / `BgGood[2]` / `BgBad` / `BgFirst` / `BgValue` / `Outside*` / `Sample[20]`。
- レジスタと状態：`CpInterrupt`、`CpProtect`、`CpStatus1`、`IbBaseLow / High`、`IbRemaining`、`GlobalStatus[2]`、`GlobalBefore[4]`、`GlobalAfter[4]`、`MaskBefore / After`、SMMU の `Fsr` / `Far` / `Fsynr`（Cp の中）。
- 後始末：`RestoreMismatch`、`RestoreFirst`、`HoldMs`、`Checks`、`Prepared`、`BackupStatus`、`HoldStatus`、`RestoreStatus`。
- breadcrumb は 0x2000 番台（いまの実装では未使用）。保持は 0x2030、復元は 0x2031 / 32、フレームは 0x2040..0x2043。
- Reason：19 は heap 不足、20 は fence の逆行。ほかは Q-1 と同じ。

**失敗したときの見分け方：**
- **前段で HeapZeroBad が出る場合：** heap の確保または 0 埋めの誤り。描画の前に止まる。
- **フレーム 0 で SMMU fault が出る場合：** FAR が 0x70100000..0x70140000 にあれば、heap region の map（flag や大きさ）の誤り。FAR がそれ以外にあれば、IB の書き換え漏れ（12 語のどれかが古いアドレスのまま）を疑う。
- **最後の絵が前のフレームの絵になる場合：** 再利用した VB に、UCHE の古い内容が残っている。IB の先頭の CACHE_INVALIDATE はそのまま残してあるので、起こらないはずである。
- **TailBad が出る場合：** GPU が確保していない heap に書いた。TS のアドレスか、MRT / blit の宛先の誤り。
- **OldTailBad が出る場合：** どこかに古いアドレスが残り、ring の region の後半に書いた。

**危険と対策：**
- **plan の変更：** Probe2 = 511 のときだけ region を足すので、255 以下の段階の動きは変わらない。
- **時間：** H-1 は約 2 秒 + 保持 2 秒。StartDevice 全体で約 44 秒になる。長すぎる兆候が出たら、A-1 の FRAMES を減らす。
- **in flight：** 同時に投入するのは最大 2 フレームで、それぞれ別の IB / VB を使う。CPU が書くのは、まだ GPU に渡していない新しい確保だけである。解放は fence を確かめてからなので、GPU が読んでいる途中の IB / VB を CPU が書き換えることはない。
- **heap の範囲：** TP、VFD、CP が読むのは heap の中の確保済みの範囲だけで、region は map 済みである。書き込み先は TS（heap）と band（scissor で箱の中）だけである。

**分担：**
- heap region の plan と map 確認：ユーザー。
- H-1 の投入と判定の実装：ユーザー。
- allocator：ハードウェアに触らないので、ユーザーの判断で私が書いてもよい。その場合は、ホストの単体試験と一緒に、別のファイル（`epi_gpuheap.hxx`）にする。

**生成器：** scratchpad の `tools/h1ib.py`。IB11 の書き換え 12 語（ほかの語に ring の region のアドレスがないことも確かめる）、heap の使用量、ring の位置を出力する。

**この後：** H-1 が通れば、2（GMEM の連続描画）を、heap から確保した IB で組み立てる。

#### 9.21.60 H-1 の実装

Probe2 bit8 を実装した。許す値は `{0,1,3,7,15,31,63,127,255,511}`。H-1 は `Probe=0xBFFFFE80, Probe2=511` で Q-1 の復元後、同じ OOB の解除前に実行する。起動 API でも Q-1 を必須にした。255 以下では region を増やさない。

**plan と lifetime：** G-1 の plan 後、SMMU の Enable より前に `GmuH1Plan` で IOVA 0x70100000 / 0x40000 B / READ|WRITE / 非 External の region を追加する。重なり（同じ領域の再追加を含む）と region 上限を拒否し、EPI_GMU_E_GPU_MEMORY にする。物理連続・noncached の確保、0 埋め、SMMU map、通常の解放と KeepCx は既存の region 経路を使う。実行中の map / unmap は加えていない。

**allocator：** `epi_gpuheap.hxx` に CPU だけで動く first-fit allocator を置いた。単位は64 B、Alignは64/128/256。使用中と解放履歴の bitmap に加え、確保境界の bitmap を持ち、部分解放・隣り合う確保をまたぐ解放・二重解放・範囲外を拒否する。retire済みの範囲を直接Freeすることと、重複Retireも拒否する。エラーはFailCount、成功したFreeだけをFreeCountに数える。Retireは32件。LiveBytes/PeakBytesは確保したgranuleだけ、ReuseCountは解放履歴のあるgranuleを含む確保の回数である。allocator と実行状態は GMU_BOOT_TRACES の非ページプールに置き、カーネルスタックには載せない。

**準備と投入：** 前段の Status/Reason/Checks、RPTR/WPTR/shadow=265、RB_CNTL=0x20B、CCU=0x10000000、MASK=0、ring全4096語、heapの形と全256 KBの0埋めを確認する。staticをTS/FS/SAMP/BORDER/TCONST/TEXの順で確保し、offsetが `{0,80,40,100,180,200}`（16進）であることを求める。TCONST word4は0x70100200。staticの丸めた確保範囲も書いて読み返す。

61フレームについて、最初にfenceを観測してからReclaimし、新しいIBとVBを確保する。f=0のIB=0x400、VB=0x5C0を検査する。以降のoffsetは決め打ちにしない。毎フレームVBの192語すべてを書き、IB11の12語をheapのアドレスに書き換える。バリアと読み返しの後、ringの265+9fにpacketを置き、WPTRを更新する。公開したIB/VBは直後にRetireする。AHBの再送は同じWPTRに限り、2 ms/200回を上限とする。公開したメモリをtimeoutの推測だけで解放しない。

fenceの0xFFFFFFFFは未完了の目印として扱い、Reclaimには渡さない。有効な0xA3xxxxxxだけを完了値として使い、まだ投入していない値や不正な値（0xFFFFFFFF以外の0xFFxxxxxxも含む）はReason13にする。完了値の逆行はReason20。MaxInFlightは各フレーム開始時のf−Completed（未完了ならf）の最大である。f≥1ではCompleted≥f−1を待ってから16 ms待機する。最後はCompleted=60、native RPTR/WPTR/shadow=814、idle、IB remaining=0まで最大100 ms待ち、Reclaimする。FramesDoneは観測した最大の完了番号+1である。native RPTRまたはshadowが4096以上ならReason18を優先し、以後の投入とGX診断読み取りを止める。

**判定と復元：** Checksは§9.21.59のbit0..5を使い、期待値は0x3F。allocatorは128確保/122解放/Live960 B/Peak≤5120 B/Reuse≥1/退避表空/Fail0を求める。static5領域とTS、heapのHighWater以降の0埋め、動的IBアドレスを含むring全体を照合する。ringの後半16 KBは退避値と完全に一致することを求める。最終画素はQ-1と同じ整数判定である。帯と旧ring後半の退避には0x124000 Bのプールを使い、転送・診断が通れば2秒保持する。失敗時は保持を飛ばし、退避済みの帯はbreadcrumb等の失敗にもかかわらず必ず復元・照合・解放する。既存のslumber/reset/rpmh_stop/idle/SMMU Disable/KeepCxは維持する。heapは復元せず、既存のregion解放に任せる。

**GpuGmuH1（REG_BINARY、1124 B / 281 dw）**：ULONGまたはNTSTATUSを次の順で置く。Cpは既存G-2形式140 B。

```
Cp, QChecks, QReason, CcuLive, RbCntlLive,
RegionCount, HeapIova, HeapSize, HeapFlags, HeapPaLow, HeapPaHigh, HeapMapped, HeapZeroBad, HeapZeroFirst,
LiveBytes, PeakBytes, HighWater, AllocCount, FreeCount, FailCount, ReuseCount, RetirePending, StaticOffset[6],
IbOffsetFirst, IbOffsetLast, VbOffsetFirst, VbOffsetLast, DistinctIb,
FramesDone, FailFrame, FailFence, FailRptr, FailWptr, MaxRptrSeen, PendingAtPublish, MaxInFlight, FenceBackwards, WptrWrites,
WaitMaxUs, WaitTotalUs, ElapsedMs,
TsAfter[3], StaticBad, StaticFirst, TailBad, TailFirst, RingBad, RingFirst, RingValue, RingExpected, OldTailBad, OldTailFirst,
SqGood[2], SqBad, SqFirst, SqValue, SqExpected, TexelBad[2], SqZero, SqPad, SqBg,
BgGood[2], BgBad, BgFirst, BgValue, OutsideChanged, OutsideFirst, OutsideOld, OutsideNew, Sample[20],
CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining,
GlobalStatus[2], GlobalBefore[4], GlobalAfter[4], MaskBefore, MaskAfter,
RestoreMismatch, RestoreFirst, HoldMs, Checks, Prepared, BackupStatus, HoldStatus, RestoreStatus,
IbOffset[61], VbOffset[61]
```

末尾のoffset履歴を追加し、解放・再利用後でも全ring packetの期待アドレスを解読できるようにした。StaticOffsetの順は上記6領域。HeapZeroFirst/StaticFirst/TailFirstとallocatorのoffsetはheap先頭からのバイト数、OldTailFirstは旧ring allocation先頭からのバイト数、RingFirstはDWORD index、画素のFirst/RestoreFirstは帯先頭からのバイト数。SqGood/BgGoodは偶数行・奇数行の順で、Sample/TexelBadはQ-1と同じ。未読値・未検出位置はFFFFFFFF、未実行statusはNOT_FOUND。FramesDone/MaxRptrSeen/PendingAtPublish/MaxInFlight/FenceBackwards/WptrWrites/WaitMaxUs/WaitTotalUs/HoldMs/Checks/Preparedは0から始める。allocatorの集計値は終了時の状態を写す。

WptrWritesはAHB再送を含む。WaitMaxUs/WaitTotalUsは完了待ちの時間、ElapsedMsは最初の投入から最後のdrainまで（フレーム間pauseを含み、2秒保持は含まない）。Reason19はallocator失敗、20はfence逆行で、ほかはQ-1と同じ。安全なteardown後のCP失敗はGpuGmuStatus=15、teardown不成立は8/KeepCxを優先する。診断は保持前に保存・flushし、cleanupとkeepの両方で最終値を保存する。

| breadcrumb | 内容 |
|---|---|
| 0x2000/01 | map、前段・heapの確認 |
| 0x2002/08 | global fault、帯と旧ring後半の退避 |
| 0x2003 | staticの確保・準備・照合 |
| 0x2040..43 | f=0,16,32,48の進捗 |
| 0x2004 | 最後の完了・idle待ち |
| 0x2010..1B/2020 | CP/RBBM/MASK、global faultの診断 |
| 0x2030 | 保存・flushと2秒保持 |
| 0x2031/32 | 帯の復元、復元照合 |

机上試験用に、allocatorの境界・揃え・断片化・誤ったFree・retireの重複/満杯・Reclaim順序、未初期化/不正/逆行fenceのケースを追加した。shimはjobの完了を遅らせ、完了前のIB/VBが書き換わっていないことを記録した複製と照合する。高速完了と遅いGPU、準備・画像・メモリ破損、timeout、範囲外RPTR、IRQ、保存・map・pool・復元の失敗、SMMU map失敗とKeepCxも試験ケースに加えた。このモデルは実機の描画を保証しない。

静的照合では、IBの12語の書き換えと旧ringアドレスの除去、固定offset、WPTR=814、ABI=1124 B、plan→map→Enableの順序を確認した。独立した区間リストのfirst-fit計算では、高速完了時のPeak2176 B/HighWater0x8C0/再利用120回、遅い完了時のPeak3392 B/HighWater0xD80/再利用118回となり、どちらも128確保・122解放・Live960 B・MaxInFlight≤2を満たした。C++ホスト試験、ビルド、署名、配置、実機実行、版番号変更、commitは行っていない。

#### 9.21.61 H-1 の実機結果（v81 失敗、v82 成功）

**v81（DriverVer 20.0.2.81、oem139）：Checks 0x37。** bit3（TS とフェンスの値）だけが失敗した。ほかの数値は v82 と同じだった。

- 原因は仕様（§9.21.59）の誤り。TS の期待値を CAFE001D / CAFE001E と書いていた。
- H-1 の IB は IB11 の写しで、パッチを当てるのはアドレスの 12 語だけ。TS に書く値は IB11 のまま CAFE001B / CAFE001C なので、GPU が書いた値のほうが正しい。
- 直したもの（ドライバの動作は変えていない）：
  - `epi_gmu.cxx` の bit3 の期待値を CAFE001B / CAFE001C にした。
  - §9.21.59 の TS の行を直した。
  - shim の TS の模型も直した。heap の TS の値を IB の中の値から取るようにし、最後のフレームで heap を壊す処理は TS を書いた後に移した。

**v82（DriverVer 20.0.2.82、oem140）：成功。** 再起動の直後（v34-akat）に Probe 0xBFFFFE80 と Probe2 **511** を指定し、restart-device を 1 回実行した。

- GpuProbeStatus 0、GpuGmuStatus 0。breadcrumb は最後に 0xFFFF になった。
- 前段の Q-1 も QChecks 0x3F だった。

**判定：** Checks **0x3F**、Reason 0。

| 項目 | 結果 |
|---|---|
| heap | PA 0x2_7FF58000、IOVA 0x70100000、0x40000 B。map され、ゼロ確認も OK |
| 確保 | Alloc 128、Free 122、Fail 0。Reuse 120、RetirePending 0 |
| 使用量 | Live 960 B、Peak 2176 B、HighWater 2240 B |
| 静的な offset | TS 0、FS 0x80、SAMP 0x40、BORDER 0x100、TCONST 0x180、TEX 0x200（仕様どおり）。DistinctIb 1 |
| フレーム | FramesDone **61**、MaxRptrSeen 814、FenceBackwards 0 |
| 時間 | ElapsedMs 1932 |
| 同時に処理中のフレーム | PendingAtPublish 61、**MaxInFlight 1** |
| RPTR / WPTR / shadow | 265 → **814** |
| heap の TS とフェンス | CAFE001B / CAFE001C / **A300003C** |
| メモリ | StaticBad 0、TailBad 0、RingBad 0、OldTailBad 0 |
| 正方形 | SqGood 12800 × 2 |
| 背景 | BgGood 19968 × 2、OutsideChanged 0 |
| CP | IbBaseLow 0x70100400、IbRemaining 0。エラー割り込みと fault はなし |
| 後始末 | HoldMs 2000、RestoreMismatch 0 |

**わかったこと：**
- 後から足した heap region（0x70100000）に置いた IB、VB、shader、sampler、texture で、そのまま描画できた。
- allocator で確保・解放を繰り返しても壊れなかった。フェンスで Retire / Reclaim し、領域は再利用された（Reuse 120）。
- 2 フレームを同時に処理する状態には、実際にはならなかった。各フレームの後に 16 ms 待っていて、その間に GPU が処理を終えるので、MaxInFlight は 1 のままだった。
  - そのため、IB は毎フレーム 0x400、VB は 0x5C0 に確保された。
  - フェンスより前に解放した領域を使い回していないかの確認は、次の段階でフレーム間の待ちをなくして行う。

**後の段階の前提（H-1 の後）：**
- ring の dword 265..813 は H-1 の packet。j=1 が 0x70100000+IbOffset[f]、j=6 が 0x70100008、j=8 が A3000000|f。それ以外は Q-1 の規則のまま。
- WPTR / RPTR / shadow は 814。
- heap region は map されたままで、静的なオブジェクトは上の offset にある。

#### 9.21.62 B-1 の提案：GMEM で、heap から確保した IB を使って連続描画し、2 フレームを同時に処理させる（文章仕様）

H-1 の回る正方形（Q-1 と同じ絵）を、M-1 の GMEM（tile 描画）で毎フレーム描く。IB と VB は H-1 の heap から毎フレーム確保する。フレームの間の待ち（H-1 の 16 ms）は入れない。

この段階で新しく確かめることは次の 4 つである。

- **GMEM での連続描画：** M-1 は 1 回だけだった。B-1 では、GMEM への切り替え、12 tile の load・draw・store、sysmem への切り戻しを 61 回繰り返す。
- **背景と正方形を GMEM で 1 回の draw で描く：** Q-1 の texture の背景列と 12 頂点の VB を、そのまま tile の中で描く。
- **2 フレームを同時に GPU に渡す：** H-1 では一度も起きなかった（MaxInFlight 1）。B-1 では、GPU 側で待つ packet（CP_WAIT_REG_MEM）を使って GPU をわざと止め、その間に次のフレームを確保・投入する。これで「GPU が処理中の IB / VB を CPU が書かない」ことを、確実に確かめる。
- **GPU が memory を見て待つ packet：** CP_WAIT_REG_MEM はまだ使ったことがない。B-1 では、すべてのフレームの IB の先頭に置く。

**前提の事実：**
- **H-1 の後の状態：**
  - RPTR / WPTR / shadow は 814、`CP_RB_CNTL` は 0x20B、RB_CCU_CNTL は 0x10000000。
  - heap region（IOVA 0x70100000、0x40000 B）は map されたまま。
  - allocator は static の 6 つ（960 B）だけを確保した状態で、退避の表は空。
  - フレームの領域だった 0x400..0x8C0 には、H-1 のフレームの古い中身が残っている（解放済み）。
- B-1 は **H-1 と同じ allocator をそのまま使い続ける**。初期化し直さない。H-1 の static の FS / SAMP / BORDER / TCONST / TEX も、書き直さずに使う。
- **heap region は、Probe2 の bit8 が立っているときに plan に足す**（H-1 の「511 のときだけ」を「bit8 が立っているとき」に読み替える。B-1 の 1023 でも足す）。
- 描画の state は IB11 の群 S（dw 0..48、49 語）と同じ。heap のアドレスに書き換える 8 語は H-1 と同じ（dw 12 / 20 が FS、23 / 26 が BORDER、30 / 33 が SAMP、37 / 40 が TCONST）。IB11 の群 A / B（sysmem 用の scissor・MRT・draw・TS）は使わない。
- GMEM の部分は M-1 の表（`epi_gmu_m1_table.inc`）を使う。変えるのは次の点だけである。
  - IB10S の 2 つの TS の宛先（data[43] / [44] から heap へ）。
  - IB10PA / PB の VFD_FETCH の BASE（heap の VB）と SIZE（0xC0 から 0x180、12 頂点）。
  - tile の本体はどちらのパスも **IB10TB（LOAD → draw → STORE）**。draw の頂点数を 6 から **12** にする。
  - tile ごとの PC_CCU_RESOLVE_TS の宛先と値。
- **パス A も LOAD にする理由：** 背景の draw は箱（列 412..667）の全体を塗る。一方で blit scissor は 16×4 単位に揃えた列 400..671 で、箱より 12 + 4 列広い。M-1 のように clear すると、この余りの列が clear 色に変わる。LOAD すれば、余りの列は sysmem の値のまま store で書き戻されるので、変わらない。
- **CP_WAIT_REG_MEM（opcode 0x3C、6 語）：** Linux `adreno_pm4.xml` と Turnip での使い方。
  - 語 0 は FUNCTION（bit0..2。WRITE_EQ = 3）と POLL（bit4..5。POLL_MEMORY = 1）で、**0x13**。
  - 語 1 / 2 は待つ memory のアドレス lo / hi。語 3 は比べる値（REF）。語 4 は MASK（0xFFFFFFFF）。語 5 は DELAY_LOOP_CYCLES（Turnip と同じ **16**）。
  - header は **0x70BC8006**。
  - `(memory & MASK) == REF` になるまで CP がその場で待つ。後ろの packet は実行されない。

**heap の追加の static（B-1 の始めに 1 回だけ確保）：**

| 名前 | 大きさ | Align | offset | IOVA | 中身 |
|---|---|---|---|---|---|
| TS2 | 64 B（1 granule） | 64 | **0x1C0** | 0x701001C0 | 16 語。下の表。始めに書く |

- first fit なので、H-1 の static の間に残っていた 0x1C0..0x200 の 1 granule に入る。違えば前段の失敗（Reason 13）にする。

| TS2 の語 | IOVA | 用途 | 始めの値 | 最後の期待値 |
|---|---|---|---|---|
| 0..11 | 0x701001C0 + 4k | tile k の後の PC_CCU_RESOLVE_TS | 0xFFFFFFFF | `0xB4000000 \| (60<<8) \| k` = 0xB4003C00..0xB4003C0B |
| 12 | 0x701001F0 | IB10S の PC_CCU_FLUSH_COLOR_TS | 0xFFFFFFFF | 0xB2000100（IB10S の値のまま） |
| 13 | 0x701001F4 | IB10S の PC_CCU_FLUSH_DEPTH_TS | 0xFFFFFFFF | 0xB2000101（同上） |
| 14 | 0x701001F8 | フレームの fence（ring の CACHE_FLUSH_TS） | 0xFFFFFFFF | `0xA4000000 \| 60` = 0xA400003C |
| 15 | 0x701001FC | gate（CP_WAIT_REG_MEM が見る語） | **0xA5000000** | 0xA5000032 |

- TS の値は、IB に書いた値のまま GPU が書く（H-1 の v81 の教訓）。tile の TS の値はフレームごとに違い、CPU が IB に書く。

**フレームごとの IB（701 語 = 2804 B、44 granule、Align 64）：** 各部をつなげて 1 本の IB にする。中から別の IB は呼ばない（IB2 は使わない）。

| dw | 長さ | 中身 | フレームごとに変わる語 |
|---|---|---|---|
| 0..6 | 7 | CP_WAIT_REG_MEM：`70BC8006 00000013 701001FC 00000000 (REF) FFFFFFFF 00000010` | dw 4 の REF = G(f) |
| 7..55 | 49 | IB11 の群 S（8 語を heap のアドレスに書き換える） | なし |
| 56..100 | 45 | IB10S。dw 58 = 0x701001F0、dw 63 = 0x701001F4 | なし |
| 101..121 | 21 | IB10PA。dw 105 = VB、dw 107 = 0x180 | dw 105 |
| 122..385 | 6 × 44 | パス A の tile k = 0..5：SEL k（16）、IB10TB で頂点数 12（23）、PC_CCU_RESOLVE_TS（5） | 各 tile の最後の語 |
| 386..406 | 21 | IB10PB。dw 390 = VB + 384、dw 392 = 0x180 | dw 390 |
| 407..670 | 6 × 44 | パス B の tile k = 6..11（同じ形） | 各 tile の最後の語 |
| 671..700 | 30 | IB10E | なし |

- tile k の PC_CCU_RESOLVE_TS は `70460004 0000001A (0x701001C0 + 4k) 00000000 (0xB4000000 | f<<8 | k)`。値の語は、k < 6 なら dw `165 + 44k`、k ≥ 6 なら dw `450 + 44(k−6)`。
- tile k の SEL と tile の格子・順序は M-1 と同じ（SEL k を書き換えずに使う）。
- IB の中に、ring の region（0x70010000..0x70018000）のアドレスが 1 つも残らないこと（生成器で確かめた）。
- フレーム 0 の IB の全語は、生成器が `b1_ib_f0.txt` に出す（VB = 0x70100F00 のとき）。

**gate の値 G(f)：**
- gate を使うフレーム（**gate フレーム**）は g ∈ {**10, 30, 50**}。
- G(f) は `0xA5000000 | (f 以下で最大の gate フレーム。なければ 0)`。
  - f = 0..9 は 0xA5000000、10..29 は 0xA500000A、30..49 は 0xA500001E、50..60 は 0xA5000032。
- gate の語の値は、始めは 0xA5000000。CPU は gate フレーム g の**次のフレーム g+1 を投入した後で**、0xA5000000|g を書く。
- そのため、gate フレーム g の IB は、CPU が gate を書くまで先頭で止まる。ほかのフレームは、gate の値がもう一致しているので止まらない（CP_WAIT_REG_MEM は毎フレーム実行されるが、すぐに通る）。

**VB：** H-1 と同じ（768 B、前半がパス A、後半がパス B、正方形は表 `(2f) % 120`、背景の 6 頂点は s = 8.5、t = 0.5）。毎フレーム 192 語をすべて書く。

**ring packet：** H-1 と同じ形の 9 dw。
- `70BF8003 (0x70100000 + IbOffset[f]) 00000000 000002BD 70460004 00000004 701001F8 00000000 (0xA4000000|f)`。
- IB の大きさは 701 = **0x2BD**。
- 書く位置は ring dword `814 + 9f .. 822 + 9f`、投入後の WPTR は `814 + 9(f+1)`。最後は **1363**。折り返さない。

**heap の使い方の見込み**（生成器の first fit の計算）：
- フレーム 0 は IB 0x400..0xF00、VB **0xF00**..0x1200（H-1 のフレームの跡 0x400..0x8C0 を含むので、再利用になる）。
- 確保 123 回（TS2 1 + フレーム 122）、解放 122 回、最後の LiveBytes 1024 B（static 960 + TS2 64）。
- 同時に生きているのは最大 3 フレーム（1 フレーム 3584 B）。PeakBytes は 1024 + 3 × 3584 = 11776 B 以下。計算では、gate のあるときに 8192 B。

**手順（H-1 の復元の後、OOB 解除前）：**
1. 前段：次がすべて成り立つことを確かめる。不成立なら Reason 8 / 12 / 13 / 15 で未投入とする。
   - H-1 の Status が成功、Reason 0、Checks 0x3F。
   - RPTR / WPTR / shadow 814、`CP_RB_CNTL` 0x20B、RB_CCU_CNTL 0x10000000、MASK 0。
   - ring が H-1 の後の規則と一致する（記録した IbOffset[f] を使う）。
   - allocator：LiveBytes 960、退避の表が空、FailCount 0。
   - H-1 の static の 5 つ（FS、SAMP、BORDER、TCONST、TEX）が書いた値のまま。H-1 の TS[0..2] が CAFE001B / CAFE001C / A300003C。
2. band と、ring の region の後半 16 KB の退避は H-1 と同じ。H-1 の復元後の band を改めて退避する。
3. 準備：TS2 を `Alloc(64, 64)` で確保し（offset 0x1C0 を求める）、上の始めの値を書いて読み返す。
4. フレーム f = 0..60 について、次を繰り返す。
   1. `Completed`（TS2[14] が `0xA4000000|k` なら k、0xFFFFFFFF なら「まだない」= −1）を読む。まだないのでなければ `Reclaim(Completed)` を呼ぶ。
      - 上位 8 bit が 0xA4 でも 0xFF でもない値、または投入していないフレームの値は Reason 13。前回より小さければ Reason 20。
   2. IB（2804 B）と VB（768 B）を `Alloc` する。失敗したら Reason 19。offset を `IbOffset[f]` / `VbOffset[f]` に記録する。
      - **重なりの確認：** まだ完了していないフレーム（Completed より後で、投入済みのもの）の IB / VB の範囲と、今回の範囲が重なっていないことを確かめる。重なれば `OverlapBad` を増やして止める（Reason 13）。
   3. VB と IB を書き、バリアを置いて読み返す。違えば Reason 13。
   4. ring packet を書き、バリアを置いて読み返し、WPTR を書く。
   5. IB と VB を `Retire(…, f)` で退避の表に積む。
   6. 書いた直後に TS2[14] を一度読み、`InFlight[f]` = f − Completed（まだないなら f + 1）を記録する。
   7. **f が gate フレーム g の場合：**
      - Completed ≥ g − 1 になるまで待つ（上限 100 ms）。
      - そのあと **2 ms**（100 µs × 20 回の `KeStallExecutionProcessor`）待ち、TS2[14] がまだ g − 1 であることを確かめる（`GateHeldA`）。CP の IB1 の base を読み、`GateIbBase` に記録する（CP の先読みがあるので、判定には使わない。`0x70100000 + IbOffset[g]` の近くの値なら、gate で止まっている目安になる）。
      - 次の手順 8 の待ちは飛ばし、すぐ次のフレーム g+1 に進む。
   8. **f が gate フレームの次（f = g+1）の場合：**
      - 手順 6 で読んだ Completed がまだ g − 1 であること（g と g+1 の 2 フレームがどちらも未完了）を `GateHeldB` とする。
      - gate の語に `0xA5000000 | g` を書き、バリアを置く（`GateReleased`）。
   9. **f ≥ 1 なら、Completed ≥ f − 1 になるまで待つ**（gate フレームは手順 7 で済んでいる）。上限は 100 ms（Reason 16）。待つ間に RPTR ≥ 4096 を読んだら Reason 18、エラー割り込みは Reason 14。
   10. フレームの間の 16 ms の待ちは**入れない**。16 フレームごとに breadcrumb `0x2140 + f/16` を書く。
5. 最後に、Completed = 60、RPTR == WPTR == shadow == 1363、RBBM / CX_BUSY が idle、IB1 の残り 0 になるまで待つ（上限 100 ms）。そのあと `Reclaim(60)` を呼ぶ。RB_CCU_CNTL を CPU から読む（`CcuAfter`、期待値 0x10000000）。
6. 判定し、**2 秒保持**してから復元する。保持中の画面は角度 0 の正方形（H-1 の最後と同じ絵）。
7. 復元と照合は D-1 と同じ。途中で止まった場合も、band を map できていれば必ず復元する。
   - **途中で止まった場合の gate：** gate フレームで止まると、CP は gate の前で待ち続ける。復元の前に、gate の語にその gate フレームの値を書いて CP を進めてから、通常の後始末に入る（それでも進まない場合は、既存の slumber / reset の後始末に任せる）。
- heap の中身は復元しない。

- **gate フレームの待ちの組み立て（g = 10 の例）：** フレーム 10 を投入 → フレーム 9 の完了を待つ → 2 ms 待ってフレーム 10 が止まっていることを見る → フレーム 11 を確保・投入（このとき、10 と 11 の 2 フレームが GPU 側にある）→ フレーム 10 がまだ完了していないことを見る → gate を開ける → フレーム 10 の完了を待つ → フレーム 12 へ。

**ring の最後の内容：** H-1 の後の規則に、814..1362 を B-1 の packet で置き換えたもの。位置 `814 + 9f + j` の期待値は、j = 1 が `0x70100000 + IbOffset[f]`、j = 3 が 0x2BD、j = 6 が 0x701001F8、j = 8 が `0xA4000000|f`、ほかは上の固定の語。

**最後のフレーム（角度 0）の期待画像：** H-1 / Q-1 と同じ。
- 正方形 12800 画素 × 2 パリティが texel と完全に一致する。
- 背景 19968 画素 × 2 パリティが 0xFF202020。
- 箱の外の band は退避値のまま。blit scissor の余り（パス A の列 400..411 / 668..671、パス B の画面列 408..411 / 668..679）も、LOAD と STORE を通るだけなので退避値のままである。
- 標本は Q-1 と同じ 10 点 × 2 パリティ。

**判定（Checks）：**
- bit0：前段の条件すべて（H-1 成功、ring の状態、CCU、allocator と static の状態、TS2 の offset 0x1C0）。
- bit1：61 フレームすべてが順に完了した。
  - TS2[14] = 0xA400003C、TS2[0..11] = 0xB4003C00..0xB4003C0B、TS2[12] / [13] = 0xB2000100 / 0xB2000101。
  - RPTR / WPTR / shadow 1363、idle、IB1 の残り 0、エラー割り込みなし、CcuAfter 0x10000000。
  - fence が一度も逆行していない。`FramesDone` 61。
- bit2：allocator が期待どおりに動いた。
  - B-1 の中の数で、AllocCount 123、FreeCount 122、FailCount 0。
  - 最後の LiveBytes 1024 B、PeakBytes ≤ 11776 B、ReuseCount ≥ 1、退避の表が空。
- bit3：**2 フレームを同時に処理した。**
  - 3 つの gate フレームのすべてで、GateHeldA と GateHeldB が成り立った。
  - `MaxInFlight`（InFlight[f] の最大）が **2**（2 を超えない）。
  - `OverlapBad` 0。
  - gate の語の最後の値が 0xA5000032。
- bit4：メモリがすべて期待どおり。
  - H-1 の static の 5 つと H-1 の TS[0..2] が変わっていない。
  - heap の `HighWater` より後ろがすべて 0。
  - ring の 4096 語が上の規則と一致する。
  - ring の region の後半 16 KB が退避値と同じ。
- bit5：画面が期待どおり（上の期待画像）。
- bit6：復元後の band が退避値と完全に一致する。
- 期待値は **0x7F**。
- Reason 21：bit3 だけが成り立たない場合（gate で止まらなかった、など）。ほかの失敗の理由があれば、そちらを優先する。gate が効かなくても、描画とほかの判定は最後まで続ける。

**probe：** `EpiGpuProbe2` の bit9 を B-1 とする。
- B-1 は bit0..8 を必要とする。実行値は Probe 0xBFFFFE80 + Probe2 **1023**。
- 許す組み合わせは Probe2 ∈ {0, 1, 3, 7, 15, 31, 63, 127, 255, 511, 1023} だけで、それ以外は status 6。

**診断 `GpuGmuB1`（REG_BINARY、ABI は実装側で固定）：**
- `Cp`（G2 形式）、`HChecks`、`HReason`、`CcuBefore`、`CcuAfter`、`RbCntlLive`。
- allocator：`LiveBytes`、`PeakBytes`、`HighWater`、`AllocCount`、`FreeCount`、`FailCount`、`ReuseCount`、`RetirePending`、`Ts2Offset`、`DistinctIb`。B-1 の中の数（AllocCount など）は、B-1 の始めの値を引いたもの。
- フレーム：`FramesDone`、`FailFrame`、`FailFence`、`FailRptr`、`FailWptr`、`MaxRptrSeen`、`MaxInFlight`、`InFlight2Count`（InFlight[f] = 2 だったフレームの数。gate のない自然な重なりも数える）、`FenceBackwards`、`OverlapBad`、`WptrWrites`。
- gate：`GateHeldA[3]`、`GateHeldB[3]`、`GateFenceA[3]` / `GateFenceB[3]`（そのとき読んだ TS2[14]）、`GateIbBase[3]`、`GateReleased`（開けた数）、`GateFinal`。
- 時間：`WaitMaxUs`、`WaitTotalUs`、`ElapsedMs`（最初の投入から最後の完了まで。保持は含まない）。
- メモリ：`Ts2After[16]`、`StaticBad`、`StaticFirst`、`TailBad`、`TailFirst`、`RingBad`、`RingFirst`、`RingValue`、`RingExpected`、`OldTailBad`、`OldTailFirst`。
- 画素：H-1 と同じ `SqGood[2]` … `Sample[20]`。
- レジスタと状態：`CpInterrupt`、`CpProtect`、`CpStatus1`、`IbBaseLow / High`、`IbRemaining`、`GlobalStatus[2]`、`GlobalBefore[4]`、`GlobalAfter[4]`、`MaskBefore / After`。
- 後始末：`RestoreMismatch`、`RestoreFirst`、`HoldMs`、`Checks`、`Prepared`、`BackupStatus`、`HoldStatus`、`RestoreStatus`。
- 履歴：`IbOffset[61]`、`VbOffset[61]`、`InFlight[61]`。
- breadcrumb は 0x2100 番台。gate g の i 番目（i = 0..2）は 0x2150 + i、保持は 0x2130、復元は 0x2131 / 32、フレームは 0x2140..0x2143。
- Reason：21 は gate の確認の失敗。ほかは H-1 と同じ。

**失敗したときの見分け方：**
- **フレーム 0 の先頭で止まる（Completed がずっと −1）：** CP_WAIT_REG_MEM の形の誤り（語 0 の値、アドレス、REF）。GateIbBase が IB の先頭付近なら、gate で止まっている。エラー割り込みが出れば、packet そのものを CP が受け付けていない。
- **gate フレームで GateHeldA が成り立たない：** CP_WAIT_REG_MEM が待たずに通った（FUNCTION や POLL の誤り、または値の比べ方の違い）。描画は続くので、絵と bit3 以外の判定は確かめられる。
- **フレーム 0 で絵や TS がおかしい：** GMEM の部分（IB10S / PA / PB / TB / E）の書き換え（VB のアドレス、SIZE、頂点数）か、IB11 の群 S と GMEM の組み合わせの誤り。TS2[0..11] で、どの tile まで進んだかがわかる。
- **blit scissor の余りの列が変わる：** パス A の LOAD が効いていない。
- **最後の絵が前のフレームの絵になる：** 再利用した VB の古い内容が UCHE に残っている（IB11 の先頭の CACHE_INVALIDATE が gate の後にあることを確かめる）。
- **2 フレーム同時のときだけ絵や TS が壊れる：** CPU が処理中のフレームの領域を書いた。OverlapBad と IbOffset / VbOffset の履歴で調べる。

**危険と対策：**
- **CP を止めておく時間：** gate で止めるのは 1 回あたり 2 ms と少し。RBBM の hang 検出が出た場合は Reason 14 で止まる。そのときは待ちを 2 ms より短くする。
- **gate が開かない：** CPU の書き込みは noncached で、バリアの後に GPU から見える（H-1 の fence と同じ経路の逆向き）。開かなければ 100 ms で Reason 16 になり、手順 7 の後始末に入る。
- **GMEM の状態が残る：** 途中で止まると RB_CCU_CNTL が 0x3C400000 のまま残ることがある。M-1 と同じく CcuAfter を記録し、次の実行の前の再起動に頼る。
- **時間：** フレームの間の待ちがないので、61 フレームで数十 ms の見込み。保持を足して約 2 秒。
- **heap の範囲：** TP、VFD、CP が読むのは heap の中の確保済みの範囲と static だけである。書き込み先は TS2（heap）と band（blit scissor で箱の近くに限られる）だけである。

**分担：**
- 実装（gate、GMEM の IB の組み立て、投入、判定）：ユーザー。
- 机上試験の shim の追加：実装と一緒にユーザー。shim は、gate の語が REF と一致するまで job を進めない。

**生成器：** scratchpad の `tools/b1ib.py`。次を出力する。
- フレーム 0 の IB（`b1_ib_f0.txt`、701 語）。
- 古いアドレスが残っていないことの確認。
- ring の位置。
- heap の first fit の計算（GPU が速い場合、gate のときだけ遅れる場合、いつも 1 フレーム遅れる場合）。

**この後：** B-1 が通れば、3（DXGK の present への接続）に進む。

#### 9.21.63 B-1 の実装

`GmuB1Submit`（`epi_gmu.cxx`）として実装した。`EPI_GMU_PROBE2_B1 = 0x200`、許す値に 1023 を追加。診断 `GpuGmuB1` は 1424 B（356 ULONG）。

- **plan の条件：** `EpiGpuProbe2` の bit8 が H-1 を有効にし、`GmuH1Plan` はその H-1 の有効で呼ばれる。1023 は bit8 を含むので追加の変更は要らない。
- **IB：** `GmuB1IbWord` が 701 語を 1 語ずつ計算する。生成器 `b1ib.py` の 6 通り（f と VB の組）と全語の FNV-1a が一致する。
- **gate：** 仕様どおり。gate フレーム 10 / 30 / 50 は、投入、フレーム g−1 の完了待ち、2 ms の待ち、`GateHeldA`、次のフレームの投入、`GateHeldB`、gate を開ける、の順。
- **途中で止まったとき：** 後始末が gate の語を最後に投入したフレームの値にし、最大 100 ms 待ってから band を復元する。
- **FenceBackwards：** 後始末の待ちでも同じ fence を読むので、逆行を検出した場合は 2 以上になりうる（判定は 0 かどうかだけ）。
- **机上試験：** `gmu_shim.hxx` に B-1 の peer を足した。IB の `CP_WAIT_REG_MEM` の REF と gate の語が一致するまで、そのジョブと後続を止める。成功（Checks 0x7F、MaxInFlight 2、alloc 123 / free 122 / live 1024 / peak 8192 / reuse 119、生成器の「gate only」と一致）、gate が効かない場合（0x77 / Reason 21）、描画・heap・fence の破損、タイムアウト（gate フレームを含む）、gate 中のエラー割り込み、前段の不成立、各 breadcrumb の失敗、保存・復元・確保の失敗を確かめた。
- DriverVer 83 をビルドし、スタック検査に通った（max_frame 1456）。


#### 9.21.64 B-1 の実機結果（v83、成功）

DriverVer 20.0.2.83（oem141）で、再起動の直後（v34-akat）に Probe 0xBFFFFE80 と Probe2 **1023** を指定し、restart-device を 1 回実行した。

- GpuProbeStatus 0、GpuGmuStatus 0。breadcrumb は最後に 0xFFFF になり、デバイスは正常（CM_PROB_NONE）。
- stack は 0x11F60 / 0x113E8。
- 前段の H-1 も Checks 0x3F だった。

**判定：** Checks **0x7F**、Reason 0。

| 項目 | 結果 |
|---|---|
| 前段 | HChecks 0x3F、CcuBefore 0x10000000、RbCntlLive 0x20B、TS2 の offset 0x1C0 |
| フレーム | FramesDone **61**、FailFrame なし、WptrWrites 61、MaxRptrSeen 1363、FenceBackwards 0 |
| RPTR / WPTR / shadow | 814 → **1363**（0x553） |
| TS2 | tile の TS 0xB4003C00..0xB4003C0B、flush 0xB2000100 / 0xB2000101、fence **0xA400003C**、gate **0xA5000032** |
| CCU | CcuAfter 0x10000000（61 回とも sysmem に戻った） |
| 時間 | ElapsedMs **31**（61 フレームで、1 フレーム約 0.5 ms）。WaitMaxUs 0 |
| gate | 3 回とも GateHeldA / GateHeldB が成り立った。gate で待っている間の fence は 0xA4000009 / 0xA400001D / 0xA4000031（g − 1）。GateIbBase はどれも 0x70100400（gate フレームの IB の先頭） |
| 同時に処理中のフレーム | **MaxInFlight 2**、InFlight2Count **3**（フレーム 11、31、51 だけ）。ほかのフレームは 1 |
| 確保 | Alloc 123、Free 122、Fail 0、Reuse 119、RetirePending 0、OverlapBad 0 |
| 使用量 | Live 1024 B、Peak **8192** B、HighWater 0x2000、DistinctIb 2 |
| 配置 | IB は 0x400 と 0x1200、VB は 0xF00 と 0x1D00 を、フレームごとに交互に使った |
| メモリ | StaticBad 0、TailBad 0、RingBad 0、OldTailBad 0 |
| 正方形 | SqGood 12800 × 2、TexelBad 0、SqBg 0 |
| 背景 | BgGood 19968 × 2（0xFF202020）、OutsideChanged 0（blit scissor の余りの列も変わっていない） |
| 標本 | 10 点すべて、偶数行・奇数行とも期待値どおり |
| CP | IbBaseLow 0x70100400、IbRemaining 0。エラー割り込み、protect、global fault はなし。SMMU の Fsr 0x400 / Fsynr 0xF001B は以前からの古い値 |
| 後始末 | HoldMs 2000、RestoreMismatch 0 |

**わかったこと：**
- GMEM での描画（GMEM への切り替え、12 tile の LOAD・draw・STORE、sysmem への切り戻し）を、61 回続けても正しく動いた。最後の絵は Q-1 / H-1 と同じで、許容 0 で一致した。
- 両パスを LOAD にしたので、blit scissor の余りの列は 1 画素も変わらなかった。
- CP_WAIT_REG_MEM（0x70BC8006、POLL_MEMORY、WRITE_EQ）は仕様どおりに働いた。
  - gate の値が一致するまで、CP は IB の先頭で待った。2 ms 待っても fence は進まなかった。
  - CPU が noncached の memory に書いた値を見て、先に進んだ。
  - 一致しているフレームでは、すぐに通った。
- 2 フレームを同時に GPU に渡した状態で、CPU は別の領域に次のフレームを確保して書いた。どちらのフレームの絵と TS も正しかった。
- フレーム間の待ちをなくすと、GPU は CPU が次のフレームを準備する間に処理を終える（gate のないフレームは InFlight 1）。完了の確認が次のフレームの確保の後になるので、IB と VB は 2 か所を交互に使った。
- 1 フレームの GMEM 描画は 0.5 ms 程度で、ring の 1 回の待ちは 1 tick 未満だった。

**後の段階の前提（B-1 の後）：**
- ring の dword 814..1362 は B-1 の packet。j = 1 が `0x70100000 + IbOffset[f]`（0x400 と 0x1200 が交互）、j = 3 が 0x2BD、j = 6 が 0x701001F8、j = 8 が 0xA4000000|f。それ以外は H-1 の後の規則のまま。
- WPTR / RPTR / shadow は 1363。
- allocator は static の 7 つ（1024 B）を確保した状態。TS2 は上の値。
- RB_CCU_CNTL 0x10000000、bin の設定は sysmem 用の値。

**この後：** 3（DXGK の present への接続）に進む。

#### 9.21.65 段階 3 の分け方と P-1 の提案：GPU を動かしたまま StartDevice を抜け、worker thread で使い続ける（文章仕様）

段階 3（DXGK の present への接続）は、次の 2 つに分ける（2026-11-14 にユーザーが決めた）。

- **P-1（この節）：GPU の寿命。** これまでの GPU は、StartDevice の中の 1 回きりの probe だった。最後に必ず後始末（OOB の解放、slumber、CM3 の reset、rpmh_stop、idle の確認、SMMU の Disable）をしていた。P-1 では、B-1 の後に後始末をせず、**GPU を動かしたまま StartDevice を抜ける**。そのあと、専用の worker thread が CP を持ち続ける。後始末は StopDevice（または異常・上限）のときに行う。
- **P-2（次の段階）：present。** PresentDisplayOnly の dirty rect を、CPU が heap の staging に写す。GPU はそこから画面へ blit する（ユーザーの選択。SMMU の実行時の map は使わない）。P-2 の仕様は P-1 の結果を見て書く。

P-1 では画面（band）に触らない。worker が GPU に渡すのは、heap の中だけで完結する小さな仕事（fence と、IB の中の TS）である。画面への描画を除くことで、desktop の present（CPU の blit）と GPU の書き込みが同じ画面を奪い合うことを避ける。

**前提の事実：**
- いまの probe は `EpiGpuProbe`（`bdd.cxx` の StartDevice から呼ぶ）の中で動く。GX 側の作業は `KeExpandKernelStackAndCalloutEx` の中で行い（stack の最小は 0x113E8 前後）、最後に後始末をして戻る。
- 後始末が安全に終わらなかったときは、`g_KeptGmu` に GMU の文脈を残し（KeepCx）、次の起動では GMU に触らない。P-1 の「動かしたまま残す」は、これを意図的に、安全な状態で行うものである。
- B-1 の後の状態：RPTR / WPTR / shadow 1363、`CP_RB_CNTL` 0x20B（16 KB の ring）、RB_CCU_CNTL 0x10000000。heap は static の 7 つ（1024 B）を確保した状態で、退避の表は空。band は復元済み。
- 割り込みは使っていない（§9.21.16 の ISR は未実装）。P-1 でも fence は polling で見る。
- OOB GPU_SET の投票は、probe の間ずっと保持している。P-1 の session の間も保持し続ける（GX の power collapse や IFPC は起こさない）。

**probe：** `EpiGpuProbe2` の bit10 を P-1 とする。
- P-1 は bit0..9 を必要とする。実行値は Probe 0xBFFFFE80 + Probe2 **2047**。
- 許す組み合わせは Probe2 ∈ {0, 1, 3, …, 1023, 2047} だけで、それ以外は status 6。
- probe の値は、これまでと同じく実行の始めに 0 に戻す。そのため、次の StartDevice（restart-device の後）では GPU に触らない。

**引き継ぎ（handover、StartDevice の中）：**
1. B-1 が成功したこと（Checks 0x7F、Reason 0）と、上の状態を確かめる。成り立たなければ P-1 は行わず、いままでどおり後始末して戻る（`SessionReason` 8）。
2. session の文脈（GMU / CP / SMMU / heap / allocator / map の情報、ring の位置）を、NonPagedPool の 1 つの構造体 `EPI_GPU_SESSION` にまとめる。これは StartDevice より長く生きる。グローバルの `g_GpuSession` から指す（`g_KeptGmu` と同じ扱い）。
3. static を 1 つ足す：**SESS**（64 B、Align 64）。first fit で offset **0x400**（IOVA 0x70100400）になる。違えば引き継ぎをやめて後始末する。
   - SESS[0] = fence（ring の CACHE_FLUSH_TS の宛先）。始めは 0xFFFFFFFF。
   - SESS[1..15] = 0。
4. worker thread を `PsCreateSystemThread` で作る。作れなければ後始末して戻る（`SessionReason` 5）。
5. probe の後始末（OOB の解放から SMMU の Disable まで）を**行わずに**、`EpiGpuProbe` から戻る。GX 側の map（`gpu`、`cp`、`gpucc` など）も解放しない。
   - band の map と退避の pool は、B-1 の復元の後に解放してよい（P-1 では使わない）。
6. `GpuSessionState` = 1（running）を EpiDiag に書く。

**worker thread：**
- 全体を `KeExpandKernelStackAndCalloutEx` の中で動かす（probe と同じ stack の余裕を持たせる）。
- 優先度は通常（8）で、PASSIVE_LEVEL で動く。EpiDiag の key は、worker が自分で `IoOpenDeviceRegistryKey` で開く。
- **heartbeat** を 100 ms ごとに 1 回行う（`KeDelayExecutionThread`）。heartbeat n（n = 0, 1, …）は次のとおり。
  1. SESS[0] を読んで `Completed` を求め、`Reclaim(Completed)` を呼ぶ（B-1 と同じ fence の読み方。上位 8 bit は 0xA6）。
  2. heap から IB を `Alloc(64, 64)` で確保する。失敗したら停止（Reason 19）。
  3. IB に 8 語を書き、読み返す。
     - `70460004 00000004 (IB の IOVA + 32) 00000000 (0xA7000000 | (n & 0xFFFFFF)) 70268000`（CACHE_FLUSH_TS を IB の中から、IB 自身の +32 に書かせる。そのあと CP_WAIT_FOR_IDLE）。
     - IB の +32（語 8）は 0xFFFFFFFF にする。残りの語は 0。
  4. ring packet（9 dw）を書く：`70BF8003 (IB の IOVA) 00000000 00000006 70460004 00000004 70100400 00000000 (0xA6000000 | (n & 0xFFFFFF))`。
     - ring の位置は `(1363 + 9n + j) mod 4096`。WPTR は `(1363 + 9(n+1)) mod 4096`。Q-1 と同じく、折り返しをまたぐ packet もある（約 46 秒ごとに 1 回折り返す）。
  5. WPTR を書き、IB を `Retire(…, n)` で退避の表に積む。
  6. 完了を待つ。fence が `0xA6000000|n` になり、RPTR == WPTR == shadow になるまで。上限は 100 ms（Reason 16）。RPTR ≥ 4096 は Reason 18、エラー割り込みは Reason 14。
  7. IB の +32 が `0xA7000000|(n & 0xFFFFFF)` であることを確かめる（`SlotBad`）。GPU がその heartbeat の IB を実際に読んで実行した証拠になる。
- 1 秒ごと（10 heartbeat ごと）に、診断 `GpuSession` を EpiDiag に書く（下の ABI）。
- **止める条件**（どれか 1 つで、worker は heartbeat をやめて後始末に進む）：
  - StopDevice などからの停止要求（`KEVENT` の StopEvent）。heartbeat の待ちは `KeWaitForSingleObject(StopEvent, timeout 100 ms)` で行い、要求にすぐ気づく。
  - heartbeat の失敗（上の Reason）。
  - 上限：**6000 heartbeat（約 10 分）**。試験のための安全な上限で、P-2 で見直す。
- **後始末**（worker の中で行う）：probe の最後と同じ手順（OOB の解放、slumber、CM3 の reset、rpmh_stop、idle の確認、SMMU の Disable、region の unmap と解放、CX の扱い）。結果は probe と同じ規則で `KeepCx` を決める。安全に終わらなければ `g_KeptGmu` に残す。
- 後始末の後に最後の `GpuSession` を書き、`GpuSessionState` = 2（stopped）にして、thread を終える。

**StopDevice と電源：**
- `BASIC_DISPLAY_DRIVER::StopDevice` の始めで、`g_GpuSession` があれば StopEvent を立て、thread object を **最大 5 秒** 待つ。
  - 待ちが上限を超えたら、`SessionStopTimeout` = 1 を記録し、session の構造体は解放しない（thread がまだ使っている可能性があるため）。DXGK にはそのまま成功を返す。
- adapter の `SetPowerState` で D0 以外が来た場合も、同じ停止を行う（P-1 では D0 への復帰で GPU を再開しない）。
- DriverUnload でも、session が残っていれば同じ停止を行う。
- StopDevice の後の StartDevice では、probe の値が 0 なので GPU に触らない。`g_GpuSession` が残っている（停止の待ちが上限を超えた）場合は、GPU の probe を行わない。

**判定（Checks、後始末の後に最後の `GpuSession` に書く）：**
- bit0：引き継ぎの前提（B-1 が成功、ring と CCU の状態、SESS の offset 0x400、thread の作成）。
- bit1：StartDevice から戻った後に、heartbeat が 1 回以上完了した（`BeatsAfterReturn` ≥ 1）。StartDevice から戻った時刻は、`EpiGpuProbe` から戻る直前に session に記録する。
- bit2：heartbeat がすべて順に完了した。
  - `BeatsDone` = `BeatsSubmitted`、`SlotBad` 0、`FenceBackwards` 0、timeout なし。
  - 最後の fence が `0xA6000000 | ((BeatsDone − 1) & 0xFFFFFF)`。
- bit3：allocator が期待どおり。FailCount 0、停止の時点で LiveBytes 1088（static 7 つ + SESS）、退避の表が空。
- bit4：止め方が正しい。
  - `StopCause` が 1（StopDevice）、2（電源）、3（上限）のどれか。
  - 停止要求から thread の終了まで 5 秒未満（`StopLatencyMs`）。
  - 後始末が成功した（`TeardownStatus` 0、KeepCx 0）。
- bit5：fault がない。エラー割り込み、CP_PROTECT、SMMU の FSR の新しい fault、global fault のどれもない（session の前後で比べる）。
- 期待値は **0x3F**。

**診断 `GpuSession`（REG_BINARY、ABI は実装側で固定）：** 1 秒ごとと最後に書く。
- 状態：`State`（1 running、2 stopped）、`StopCause`、`SessionReason`、`Checks`（running の間は 0）、`StopLatencyMs`、`SessionStopTimeout`、`TeardownStatus`、`KeepCx`。
- 時間：`StartReturnMs`（引き継ぎから StartDevice に戻るまで）、`UptimeMs`、`BeatMaxUs`、`BeatTotalUs`。
- heartbeat：`BeatsSubmitted`、`BeatsDone`、`BeatsAfterReturn`、`FailBeat`、`FailFence`、`FailRptr`、`FailWptr`、`SlotBad`、`SlotFirstBeat`、`FenceBackwards`、`WrapCount`、`WptrWrites`、`LastFence`、`Rptr`、`Wptr`、`Shadow`。
- allocator：`LiveBytes`、`PeakBytes`、`HighWater`、`AllocCount`、`FreeCount`、`FailCount`、`ReuseCount`、`RetirePending`、`SessOffset`。
- レジスタ：`RbbmStatus`、`CpInterrupt`、`CpProtect`、`CpStatus1`、`IbBaseLow`、`IbRemaining`、SMMU の `Fsr` / `FarLow` / `FarHigh` / `Fsynr`、`GlobalBefore[4]`、`GlobalAfter[4]`、`MaskBefore / After`、GX の `Gdscr`、`GxHm`。
- breadcrumb は 0x2200 番台。引き継ぎは 0x2200..0x2204、worker の開始は 0x2210、停止要求は 0x2220、後始末は 0x2230..、thread の終了は 0x22FF。worker の間の breadcrumb は、`EpiGpuProbeStep` ではなく `GpuSessionStep` に書く（StartDevice の probe の 0xFFFF を上書きしない）。

**実機での確かめ方（1 回の実行）：**
1. 再起動の直後に Probe2 2047 で restart-device を 1 回行う。StartDevice が戻り、デバイスが正常（CM_PROB_NONE）になること。
2. 約 60 秒待ち、`GpuSession` を 2 回読む。BeatsDone が約 10 / 秒で増え、Checks 0、fault がないこと。この間、画面は普通に使えること（desktop の present は CPU のまま）。
3. もう一度 restart-device を行う（Probe2 は 0 に戻っている）。StopDevice が session を止めて後始末し、次の StartDevice は GPU に触らずに正常に戻ること。
4. 最後の `GpuSession` を読む。State 2、StopCause 1、Checks 0x3F。

**危険と対策：**
- **後始末を後に回すこと：** GPU を動かしたまま StartDevice を抜けるのは初めてである。worker が止まらないまま driver が unload されると、GPU のレジスタの map を解放した後で触る危険がある。StopDevice と DriverUnload で必ず thread の終了を待つ。待ちが上限を超えたら、session の構造体と map を残す（解放しない）。
- **電源：** OOB の投票を保持したままなので、GX は session の間ずっと on になる。10 分の上限で必ず止める。
- **CX と他の driver：** CX の投票も session の間は保持する。システムの sleep（Modern Standby）に入る前には adapter の D3 が来るはずなので、そこで止める。来ない場合の振る舞いは未確認で、試験の間は画面を消さない。
- **hang 検出：** heartbeat の IB は短く、CP はほとんど idle で待つ。B-1 の gate（2 ms の停止）でも問題はなかった。
- **registry：** worker が書くのは EpiDiag の `GpuSession` と `GpuSessionStep`、`GpuSessionState` だけ。1 秒ごとなので負荷は小さい。

**分担：**
- 引き継ぎ、session の構造体、worker thread、StopDevice / 電源 / unload での停止、後始末を worker に移すこと：GMU / GX / CP の寿命に関わるので、ユーザー。
- 机上試験の shim（StopEvent、上限、heartbeat の失敗、停止の待ちの上限）：実装と一緒にユーザー。
- 私の担当：この仕様、確かめ方のスクリプト（2 回の読み取りと、2 回目の restart-device）、診断の解読、記録。

**この後：** P-1 が通れば、P-2（present の dirty rect を heap の staging から GPU で画面に blit する）の仕様を書く。そこでは、画面全体（約 10 MB）を GPU から書けるように map すること、present と GPU の完了の順序（fence）、VSync との関係を扱う。

#### 9.21.66 P-1 の実装

`EPI_GMU_PROBE2_P1 = 0x400`（Probe2 = 2047）。heartbeat 本体と判定は `GmuP1Run` / `GmuP1Final`（`epi_gmu.cxx`）、session の寿命は `epi_gpu.cxx`。診断 `GpuSession` は `GMU_P1_TRACE`（`GMU_G2_TRACE` + 58 ULONG）。

**仕様からの変更点（1 つ）：引き継ぎの作り方。** 後始末に必要な局所変数（GMU の文脈、GX の trace、CX の元の値、SMMU、gpucc の map など）が `EpiGpuProbe` → `EpiGpuCxTest` → `EpiGmuBootTest` に広く散らばっているため、それらを構造体へ移さずに、**probe 全体を worker thread で動かす**形にした。

- Probe2 の bit10 があるとき、`EpiGpuProbe`（StartDevice）は `EPI_GPU_SESSION` を作り、`EpiGpuProbeRun`（従来の probe そのもの）を system thread で実行する。StartDevice は handover event か thread の終了を待つ。
- GMU 側は、従来の probe が OOB を解放する直前（B-1 の後、`GmuGxOob` の末尾）で `GmuP1Run` に入る。SESS（heap 0x400）の確保、前段の確認、handover の通知、100 ms ごとの heartbeat をここで行う。停止要求・失敗・6000 回で抜けると、**従来どおりの後始末**（OOB 解放、slumber、CM3 reset、rpmh_stop、idle 確認、SMMU Disable、unmap・解放、CX の扱い、KeepCx の規則）が同じ thread で続く。
- 後始末の後に `GmuP1Final` が bit1 と bit4 を判定し、最後の `GpuSession`（State 2）を書く。
- handover 以降の breadcrumb は `GpuSessionStep` に書く（`g_GmuStepName` を切り替える）。`EpiGpuProbeStep` は StartDevice 側の値のまま。
- 仕様の `SessionReason` 5（thread を作れない）は、thread を作れないとき、または session がないときに `GmuP1Run` が返す。この場合 GPU は従来どおり後始末される。

**停止：**
- `EpiGpuSessionStop(cause)`（StopDevice は 1、非 D0 の電源は 2、DriverUnload は 1）。StopEvent を立て、thread object を最大 5 秒待つ。上限を超えたら `GpuSessionStopTimeout` = 1 を EpiDiag に書き、session の構造体は解放しない。
- 上限（6000 回）は cause 3、heartbeat の失敗は cause 4（判定の bit4 は 1〜3 だけを正しい停止とする）。
- `g_GpuSession` が残っている間は新しい probe をしない。

**机上試験：** shim に P-1 の peer（ring の packet、IB の内容、fence、slot を検証して即時に完了させる）と session の hook を足した。25 回で停止（0x2D → 後始末後 0x3F）、折り返し（320 回、WrapCount 1）、6000 回の上限（cause 3、WrapCount 13）、後始末の失敗・KeepCx（0x2F）、StartDevice に戻らない（0x3D）、global fault の変化（bit5 なし）、fence なし・slot の不一致・エラー割り込み・fence の逆行・fence の形の異常、前段の不成立 6 通り、各 breadcrumb の失敗（handover の前後）を確かめた。Probe2 の許す値に 2047 を追加し、2046 / 2048 / 4095 は無効のまま。

DriverVer 84 をビルドし、スタック検査に通り（max_frame 1888）、署名した。実機では未実行。


#### 9.21.67 P-1 の実機結果（v84、成功）

DriverVer 20.0.2.84（oem142）で、再起動の直後（v34-akat）に Probe 0xBFFFFE80 と Probe2 **2047** を指定し、restart-device を 1 回実行した。

**引き継ぎと動作中：**
- 約 50 秒（前段の 10 段階）の後、breadcrumb が 0x2204 になり、`GpuSessionState` = 1 になった。デバイスは正常（CM_PROB_NONE）。
- `EpiGpuProbeStep` は 0x2204 のまま止まり、`GpuSessionStep` が 0x2210（heartbeat の繰り返し）になった。仕様どおり、probe の 0xFFFF は後始末の後に書かれる。
- 前段の B-1 は Checks 0x7F。
- 動作中の 2 回の読み取り（間隔 45 秒）：

| 読み取り | UptimeMs | BeatsDone | WrapCount | LastFence | 失敗 |
|---|---|---|---|---|---|
| 1 回目 | 380101 | 3430 | 7 | 0xA6000D65 | なし（SlotBad 0、FenceBackwards 0） |
| 2 回目 | 425349 | 3840 | 8 | 0xA6000EFF | なし |

- heartbeat は約 **9.1 回／秒**（100 ms の待ちと、1 回の処理・registry の書き込み）。BeatsSubmitted と BeatsDone は常に等しかった。
- この間、PC から WinRM で何度も読み取れた。ただし、新しい session の作成が 2 回、一時的に失敗した（再試行で通った）。P-1 との関係は未確認。

**停止（2 回目の restart-device、Probe2 は 0 に戻っていた）：**
- StopDevice が session を止め、後始末をして、次の StartDevice は GPU に触らずに正常に戻った（デバイスは CM_PROB_NONE）。
  - 2 回目の StartDevice の `GpuProbeStatus` 1 は「probe の指定なし」の意味で、期待どおり。
- 最後に `GpuSessionState` 2、`GpuSessionStep` 0x22FF、`EpiGpuProbeStep` 0xFFFF、`GpuGmuStatus` 0。`GpuSessionStopTimeout` は書かれていない。

**判定：** Checks **0x3F**、SessionReason 0。

| 項目 | 結果 |
|---|---|
| 止め方 | StopCause **1**（StopDevice）、StopLatencyMs **203**、TeardownStatus 0、KeepCx 0 |
| heartbeat | BeatsSubmitted = BeatsDone = BeatsAfterReturn = **4031**、FailBeat なし、SlotBad 0、FenceBackwards 0 |
| 時間 | UptimeMs 446749（約 7 分 27 秒）。StartReturnMs 0、BeatMaxUs 0（どれも 1 tick 未満） |
| ring | WrapCount **9**、MaxRptrSeen 4095。最後の RPTR / WPTR / shadow 0x30A（778）、IB の残り 0 |
| fence | LastFence 0xA6000FBE（= 4030） |
| allocator | Alloc 4032（SESS 1 + heartbeat 4031）、Free 4031、Fail 0、Reuse 4032、Live **1088** B、Peak 8192 B、RetirePending 0 |
| SESS | offset 0x400。最後の IB は 0x70100440（heartbeat の IB は毎回 0x440 を再利用） |
| CCU | 前後とも 0x10000000 |
| fault | CpInterrupt / CpProtect / CpStatus1 0、MASK 0、global fault は前後とも 0、SMMU の Fsr 0x400 は前と同じ古い値 |
| stack | 0x11F60 / 0x113D8 |

**わかったこと：**
- GPU を動かしたまま StartDevice を抜けられた。DXGK と desktop は普通に動き、その裏で worker thread が約 7.5 分の間 GPU を使い続けた（4031 回、失敗なし）。
- 100 ms ごとの heartbeat でも、GMU / GX は落ちなかった。OOB の投票を保持し続けるやり方で、session の間の電源は保てる。
- ring は 16 KB のまま 9 回折り返した。heap の allocator は 4000 回以上の確保・解放でも漏れや失敗がなかった。
- StopDevice からの停止は 203 ms で終わった（100 ms の待ちの中で停止要求に気づき、そのあと後始末をした）。後始末は probe と同じく成功し、次の StartDevice は正常だった。

**後の段階の前提（P-1 の後）：**
- GPU は後始末されている（次の実行は、いままでどおり再起動から）。
- P-2 は、P-1 の session の中で present の仕事を GPU に渡す形にする。

**この後：** P-2（present の dirty rect を heap の staging から GPU で画面に blit する）の仕様を書く。

#### 9.21.68 P-2 の提案：present の dirty rect を、heap の staging から GPU で画面に写す（文章仕様）

P-1 の session の中で、DXGK の `PresentDisplayOnly` の仕事を GPU に渡す。

- CPU は、dirty rect の画素を DOD の source から heap の staging に写す。
- GPU は、その staging を texture にして 1:1 の四角形を描き、画面（framebuffer）に書く。
- SMMU の実行時の map は使わない（ユーザーの選択）。画面全体は、plan の段階で 1 つの External region として map する。

速さの利点はない。CPU が staging に写すので、CPU が画面に直接写すいまの経路より遅くなる見込みである。P-2 で確かめたいのは、次の点である。

- present と GPU の完了の順序。
- source の寿命（present から戻る前に、source を読み終えること）。
- 画面全体への GPU の書き込みが正しいこと。
- うまくいかないときに CPU の経路へ戻せること。

**前提の事実：**
- **画面：** PA 0xE1000000、1080 × 2400、pitch 4320 B、1 画素はメモリ順に B, G, R, X（§9.21.37）。DOD の source も 32 bpp で、同じ並びである。
- **pitch の制約：** RB_MRT の PITCH と BASE は 64 B 単位なので、4320 B の画面には D-1 以来の 2 パス方式で書く。
  - パス A（偶数行）：base = 画面の先頭、pitch 8640。view の行 v は画面の行 2v。
  - パス B（奇数行）：base = 画面の先頭 + 4320 − 32、pitch 8640、x は +8。view の行 v は画面の行 2v + 1。
  - D-1 の band と違い、base を画面の先頭に固定し、行は scissor で選ぶ。
  - パス B の最後の画素（v = 1199、x = 1087）の最後のバイトは、画面の先頭から 0x9E33FF で、画面（0x9E3400 B）の中に収まる。
- **コピーの手段：** T-1 / Q-1 の texture 描画（FS4 の TEX_PREFETCH、NEAREST、UNNORM、FMT6_8_8_8_8_UNORM）をそのまま使う。
  - texture と描画先は同じ形式・同じ並びなので、texel の 32 bit がそのまま画素になる（8 bit の UNORM は往復で変わらない。blend はしない）。
  - 2D engine（G-5 の CP_BLIT）は、zap の前に画素が書かれなかった（§9.21.19 / 22）。zap の後には試していないので、使わない。
- **1:1 の対応：** staging は、CPU が写すときに偶数行と奇数行の 2 つの texture（A / B）に分ける。各パスの四角形は、texture の texel と画面の画素を 1:1 に対応させる。
  - 頂点の s / t は 0 .. 幅 / 0 .. 行数。
  - 画素の中心（+0.5）は、必ず対応する texel の中に落ちる。生成器で、ランダムな矩形 2000 個と画面全体について確かめた。
- **texture の記述子（TEX_CONST、64 B）：** Q-1 の TEX_CONST2 と同じで、次の欄だけを変える。
  - word1 = WIDTH（bit0..14）| HEIGHT << 15。
  - word2 = PITCH（バイト）<< 7 | TYPE 2D（1 << 29）。T-1 の `0x20002000` が PITCH 64 であることから確かめた。
  - word4 = BASE（64 B 単位に揃える）。
- P-1 の後の状態：heap には static の 7 つと SESS（0x400）がある。heartbeat の IB は 0x440 を使い回す。

**plan（ユーザーの担当）：**
- **FB region：** IOVA **0x72000000**、大きさ **0x9E4000**、PA 0xE1000000、READ | WRITE、**External**。
  - Probe2 の bit11 が立っているときだけ、D-1 と同じ位置で足す。
  - D-1 の band（0x71000000、PA 0xE1462000）とは IOVA が重ならない。同じ PA を 2 つの IOVA から見ることになる。
- 4 KB の page で 2532 枚になる。SMMU の page table（L3 の表が 5 枚以上）を確保できることを確かめる。足りなければ plan で失敗にする（EPI_GMU_E_GPU_MEMORY）。

**chunk（GPU に渡す 1 回分の仕事）：**
- dirty rect（画面の範囲に切り詰めたもの）を、行の方向に chunk に分ける。
- 1 つの chunk は、heap から 1 回の `Alloc(大きさ, 256)` で確保する。大きさは最大 **96 KB**。

| chunk 内の offset | 大きさ | 中身 |
|---|---|---|
| 0x000 | 64 B | TEX_CONST A（偶数行の texture） |
| 0x040 | 64 B | TEX_CONST B（奇数行の texture） |
| 0x080 | 384 B | VB：パス A の 6 頂点、続いてパス B の 6 頂点（T-1 と同じ `x, v, 0, 1.0, s, t, 0, 1.0`） |
| 0x200 | 456 B（114 dw） | IB |
| 0x400 | 行数 A × P | staging A（chunk の偶数行を上から順に） |
| 0x400 + 行数 A × P | 行数 B × P | staging B（chunk の奇数行） |

- P は `幅 × 4` を 64 B 単位に切り上げたもの（全幅なら 4352）。
- 1 つの chunk の行数 R は `(96 KB − 0x400) / P` を偶数に切り下げたもの。全幅なら 22 行（偶数 11 行 + 奇数 11 行）で、画面全体は 110 chunk になる。
- chunk の始めの行は奇数でもよい。そのときは B の行が A より 1 行多くなることがある。
- 片方のパスが 0 行のときは、そのパスの 6 頂点をすべて同じ点（x = v = 0）にして、画素を出さない（IB の形は変えない）。scissor は、パス A なら (0, 0)、パス B なら (8, 0) の 1 画素にする。

**chunk の IB（114 dw）：** IB11 の 4 つの部分をつなげる。生成器 `tools/p2ib.py` が全語を出す（例は `p2_ib_example.txt`）。

| dw | 長さ | もとにする部分 | 書き換える語 |
|---|---|---|---|
| 0..48 | 49 | IB11 の群 S | dw 12 / 20 = FS、23 / 26 = BORDER、30 / 33 = SAMP（H-1 の static）。dw 37 / 40 = TEX_CONST A（chunk + 0x000） |
| 49..77 | 29 | IB11 の群 A | scissor（window、2D resolve、screen の 3 組）= パス A の範囲。VFD の BASE = chunk + 0x080、SIZE = 0xC0。MRT の BASE = **0x72000000**。draw の頂点数 = 6。TS の宛先 = SESS + 4 |
| 78..84 | 7 | IB11 の dw 35..41（texture の読み込み） | アドレス 2 語 = TEX_CONST B（chunk + 0x040） |
| 85..113 | 29 | IB11 の群 B | scissor = パス B の範囲（x は +8）。VFD の BASE = chunk + 0x080 + 192、SIZE = 0xC0。MRT の BASE = **0x720010C0**。頂点数 = 6。TS の宛先 = SESS + 8 |

- パス A の scissor は、TL = (x0, vA0)、BR = (x1 − 1, vA0 + 行数 A − 1)。vA0 は chunk の最初の偶数行 / 2。
- パス B の scissor は、TL = (x0 + 8, vB0)、BR = (x1 + 7, vB0 + 行数 B − 1)。vB0 は (最初の奇数行 − 1) / 2。
- TS の値は IB11 のまま（0xCAFE001B / 0xCAFE001C）。SESS[1] / [2] に書かれる。
- 群 S の先頭の CACHE_INVALIDATE で、再利用した staging の古い内容を捨てる。パス A の後の CP_WAIT_FOR_IDLE は IB11 のままで、texture B の読み込みはその後になる。
- IB の中に、ring の region のアドレスは残らない（生成器で確かめた）。

**ring と fence：**
- heartbeat と chunk は、1 つの通し番号 seq を使う。どちらも P-1 と同じ形の 9 dw の ring packet で、fence は SESS[0] に `0xA6000000 | (seq & 0xFFFFFF)`。
- chunk の packet の IB の大きさは 114 = **0x72**。
- 同時に処理中にするのは、最大 2 chunk（B-1 と同じ規則）。chunk k を投入したら、chunk k − 1 の完了を待ってから、k + 1 を確保する。

**present の流れ：**
1. `PresentDisplayOnly`（present の thread、PASSIVE_LEVEL）が、次の条件をすべて満たすときだけ GPU の経路を使う。満たさなければ、いままでどおり CPU で写す（`CpuReason` に理由を数える）。
   - session が動いていて（State 1）、P-2 が有効で、GPU の present が止められていない。
   - `Flags.Rotate` が立っていない。BytesPerPixel が 4。NumMoves が 0（move があるときは、present 全体を CPU で行う）。
   - 写し先が PA 0xE1000000 の画面そのもの（1080 × 2400、pitch 4320、拡大や中央寄せなし）。
   - dirty rect が 1 つ以上。
2. present の thread は、要求（source の VA と pitch、dirty rect の表）を session に置き、`RequestEvent` を立てる。
3. worker は、heartbeat の待ちを `KeWaitForMultipleObjects(StopEvent, RequestEvent, 100 ms)` に変え、要求があればすぐに処理する。要求がなければ、いままでどおり 100 ms ごとに heartbeat を行う。
4. worker は、dirty rect ごと・chunk ごとに次を行う：確保、CPU による source から staging への写し、TEX_CONST・VB・IB の書き込みと読み返し、ring packet、WPTR、Retire。
5. 最後の chunk の staging を書き終えたら、worker は `SourceReleased` を立てる。**これより後、worker は source を読まない。**
6. present の thread は `SourceReleased` を待つ（上限なし）。worker の待ちはすべて 100 ms で打ち切られるので、この待ちも必ず終わる。そのあと、`GpuDone`（最後の chunk の fence）を最大 200 ms 待つ。
7. 完了したら `STATUS_SUCCESS` を返す。
8. **確かめ（`EpiGpuPresentVerify`、Device Parameters の DWORD、既定 1）：** 1 のとき、present の thread は GPU の present のたびに、画面の dirty rect を CPU で読み、source と 32 bit で比べる。違う画素があれば `VerifyBad` に数え、その rect を CPU で写し直す。以後の present は CPU の経路にする（`GpuPresentDisabled` = 1。session と heartbeat は続ける）。
9. **失敗のとき：** chunk の確保の失敗、timeout、エラー割り込みのどれかが起きたら、次のようにする。
   - worker はその present を打ち切り、`SourceReleased` と `GpuDone`（失敗）を立てる。
   - present の thread は、present 全体を CPU で写し直す。
   - session は cause 4 で止める（後始末をする）。
   - 後始末が GPU を止めるので、遅れて届く GPU の書き込みが、後の CPU の書き込みを上書きし続けることはない。

**自己試験（引き継ぎの直後、heartbeat の前に 1 回）：** desktop の present が少なくても、GPU の経路を確かめられるようにする。
1. 対象は、D-1 の箱と同じ矩形（列 412..667、行 1072..1327、256 × 256）。
2. CPU は、その矩形の今の画面の値を pool に退避する（D-1 と同じ band の map を使う）。
3. 型の source（CPU が作る。値は `0xFF000000 | (y & 0xFF) << 16 | (x & 0xFF) << 8 | ((x + y) & 1 ? 0xC0 : 0x40)`、x / y は画面の座標）を、上の present の流れで GPU に写させる。P = 1024 なので、R = 94 行で 3 chunk（94、94、68 行）になる。最初の chunk は偶数行から始まる。
4. 画面の矩形が型と完全に一致することを確かめる（`SelfBad[0]`）。
5. 退避した値を source にして、もう一度 GPU に写させる。退避値と完全に一致することを確かめる（`SelfBad[1]`）。
6. 画面には、数 ms だけ型が見える。
- 自己試験が失敗したら、P-2 の GPU の present は使わない（`GpuPresentDisabled` = 1）。退避値は CPU で書き戻し、session は P-1 と同じく heartbeat を続ける。

**probe：** `EpiGpuProbe2` の bit11 を P-2 とする。
- P-2 は bit0..10 を必要とする。実行値は Probe 0xBFFFFE80 + Probe2 **4095**。
- 許す組み合わせは Probe2 ∈ {0, 1, 3, …, 2047, 4095} だけで、それ以外は status 6。
- FB region は bit11 のときだけ plan に足す。

**判定（Checks、後始末の後に最後の `GpuPresent` に書く）：**
- bit0：前提。P-1 の引き継ぎ、FB region（IOVA、大きさ、PA、External、Mapped）、自己試験の退避。
- bit1：自己試験が両方とも完全に一致した（`SelfBad[0]` = `SelfBad[1]` = 0）。
- bit2：desktop の GPU の present が 1 回以上あり、すべてが完了した。`GpuPresents` ≥ 1、`GpuFail` 0、`VerifyBad` 0、`GpuPresentDisabled` 0。
- bit3：allocator が期待どおり。FailCount 0、停止の時点で LiveBytes 1088、退避の表が空、`MaxChunksInFlight` ≤ 2。
- bit4：止め方と後始末（P-1 の bit4 と同じ条件）。
- bit5：fault がない（P-1 の bit5 と同じ）。
- 期待値は **0x3F**。P-1 の `GpuSession` も、これまでどおり書く（Checks 0x3F を期待）。

**診断 `GpuPresent`（REG_BINARY、ABI は実装側で固定）：** 1 秒ごとと最後に書く。
- `Checks`、`State`、`FbIova`、`FbSize`、`FbPaLow`、`FbMapped`、`SelfBad[2]`、`SelfFirst[2]`、`SelfValue[2]`、`SelfExpected[2]`、`SelfChunks`。
- present：`Presents`（PresentDisplayOnly の総数）、`GpuPresents`、`CpuPresents`、`CpuReason[6]`（session なし、無効化、Rotate、BPP、move、写し先の不一致）、`GpuRects`、`GpuChunks`、`GpuPixels`（下位・上位）、`GpuFail`、`GpuFailReason`、`VerifyBad`、`VerifyFirstX / Y`、`VerifyValue`、`VerifyExpected`、`GpuPresentDisabled`。
- 時間：`GpuPresentMaxUs`、`GpuPresentTotalUs`、`CpuPresentMaxUs`、`CpuPresentTotalUs`、`SourceHoldMaxUs`（要求から `SourceReleased` まで）。
- chunk：`MaxChunksInFlight`、`MaxChunkBytes`、`Seq`（最後の通し番号）。
- breadcrumb は 0x2300 番台（自己試験 0x2300..0x2307、present の処理中 0x2310、present の失敗 0x2320）。worker の breadcrumb は `GpuSessionStep` に書く。

**実機での確かめ方：**
1. 再起動の直後に Probe2 4095 で restart-device を 1 回行う。引き継ぎの後、`GpuPresent` の SelfBad が 0 であること。
2. 約 2 分、画面を使う（時計の更新、アプリの起動、文字の入力など。スクロールは move になるので CPU の経路になる）。`GpuPresent` を 2 回読み、GpuPresents が増え、VerifyBad が 0 であること。目で見て、画面の崩れがないこと。
3. もう一度 restart-device を行い、止め方と後始末（P-1 と同じ）を確かめる。

**危険と対策：**
- **画面全体への GPU の書き込み：** scissor で dirty rect の中に限る。パス B の base は画面の 32 B 手前ではなく、画面の中にある（画面の先頭 + 4288）。x は 8 以上にしかならないので、前の行の最後の 8 画素には書かない。
- **source の寿命：** present の thread は、worker が source を読み終えるまで必ず待つ。worker の待ちはすべて上限つきである。
- **遅さ：** 全画面の present は 110 chunk になり、CPU の経路より何倍も遅いかもしれない。時間を記録し、P-3 以降で staging を省く方法（source の page を実行時に map する）を考える材料にする。
- **VSync：** present は同期的に完了するので、DXGK から見た VSync の扱いは変えない。
- **heap：** 1 chunk 96 KB × 2 と static で 200 KB 程度。heap の 256 KB に収まる。heartbeat の IB（64 B）と同じ heap を使うので、断片化しても確保できるよう、chunk の確保に失敗したら、完了を待って Reclaim してから 1 回だけやり直す。それでも失敗なら present の失敗とする。

**分担：**
- FB region の plan、worker の chunk の投入、自己試験、判定：ユーザー。
- present の側（`PresentDisplayOnly` の振り分け、要求と待ち、確かめ、CPU の経路への戻し、`CpuReason` などの数）：DXGK の側で、SMMU / GMU / GX / CP には触らない。ユーザーの判断で、私が書いてもよい。
- 生成器：`tools/p2ib.py`。chunk の IB の全語、scissor と FB のアドレスの計算、1:1 の対応の確かめ（ランダムな矩形 2000 個と画面全体）を出す。

**この後：** P-2 が通れば、段階 3 の present の接続ができたことになる。次は、staging を省く（source の page を実行時に SMMU へ map する）か、GPU の present を既定にするかを決める。

#### 9.21.69 P-2 の GPU 側の実装（plan、chunk、自己試験、判定）

`EPI_GMU_PROBE2_P2 = 0x800`（Probe2 = 4095）。`epi_gmu.cxx` の `GmuP2*` と `GMU_P2_TRACE`（診断 `GpuPresent`）。present の側（`epi_present.*`、`blthw.cxx`、`bdd.cxx`）は別に書かれているので、触っていない。

- **plan：** `GmuP2Plan` が FB region（IOVA 0x72000000、0x9E4000 B、PA 0xE1000000、READ|WRITE、External）を、Probe2 の bit11 のときだけ足す。SMMU の page table（L3 の表）は map の時に確保され、足りなければ `EPI_GMU_E_SMMU_MAP` になる（plan の時点では数えられない）。
- **chunk：** `GmuP2Layout` / `GmuP2IbWord` / `GmuP2Vertex` / `GmuP2TexWord`。IB の 114 語と VB の 96 語は、`p2ib.py` の 7 通り（全幅、箱の 2 chunk、奇数行だけ、1 画素、幅 800 など）と FNV-1a が一致した。確保は `Alloc(大きさ, 256)`、上限 96 KB、失敗したら完了を待って Reclaim し、1 回だけやり直す。fence と slot の通し番号は heartbeat と共有（`W->Submitted`）。
- **worker の loop：** 待ちは、mailbox が開いているときだけ `EpiGpuSessionWaitRequest`（StopEvent と要求）。要求があれば `GmuP2Present`（chunk を 1 つ投入したら、1 つ前の完了を待つ。最大 2 chunk）、なければ 100 ms ごとの heartbeat。最後の staging を書いた後に `SourceReleased`、最後の fence の後に Complete。失敗は Complete（失敗）、cause 4 で停止。診断は 1 秒ごと（時間で判断）。heartbeat の上限（6000 回）に加え、11 分の上限も入れた。
- **自己試験：** 引き継ぎの直後、D-1 の箱（256×256）で、型と退避値を GPU で写し、両方が完全に一致するか確かめる（3 chunk）。GPU のエラーは session を止める。画素の不一致だけなら、P-2 を無効にして session は続ける。退避値は CPU で書き戻す。mailbox は自己試験が通ったときだけ開く。FB region がないときも P-2 だけ無効にする。
- **判定：** bit0 前提（FB region と退避）、bit1 自己試験、bit2 desktop の GPU present（present 側の統計）、bit3 allocator と同時 2 chunk 以下、bit4/5 は P-1 と同じ条件。
- **present 側との境界：** `epi_gmu.hxx` の `EpiP2*`（primitive 型だけ）。`epi_gpu.cxx` が `epi_present.hxx` の API に橋渡しする。`EpiGpuSessionRequestStop(cause)`（present thread が呼ぶ。待たない）も `epi_gpu.cxx` にある。
- **机上試験：** shim の GPU が、IB に書かれた scissor・texture・MRT の base を読んで画面を描く。全画面 110 chunk と、奇数行・1 画素・最終行を含む複数 rect で、画面が source と完全に一致し、rect の外は 1 画素も変わらないことを確かめた。自己試験の不一致（1 回目・2 回目）、FB region なし、chunk 中の fence 欠落・エラー割り込み・fence の異常、自己試験の GPU エラーも確かめた。


#### 9.21.70 目標の決定：B（Windows の画面を GPU で描く）と、その道のり（2026-11-14）

**決定（ユーザー）：**
- 目標は B とする。DWM と D3D のアプリが Adreno で描く。いまの DOD のまま GPU が画面に写すだけ（A）では止まらない。
- UMD は、D3D11 の UMD DDI を新しく書き、中身は Turnip（Vulkan、MIT）に流す。shader は DXBC → SPIR-V → NIR → ir3 とする。DXBC から SPIR-V への変換は、DXVK の変換器（zlib）の流用を候補にする。
- P-2 は仕上げる（GPU が SMMU を通して画面全体に正しく書けることの実機確認として）。P-3（staging を省く）は行わない。P-2 の IB と順序の仕組みは W-4 の blt と W-2 の paging copy で再利用する。DOD の中の受け渡し（epi_present.cxx の mailbox）は W-1 で作り替える。

**事実（Microsoft Learn など）：**
- DWM は既定の adapter でしか動かない。render-only の adapter は client で主 GPU になれない。したがって、表示と描画を 1 つで持つ完全な WDDM driver が要る。DOD の横に render-only の driver を足しても、DWM の合成は GPU に移らない。
- DWM は D3D11 を使う。したがって D3D の UMD が要る（CONCEPT.md の非ゴールを 2026-11-14 に見直した）。
- Mesa の d3d10umd（Gallium の D3D10 UMD）は D3D10 だけで TGSI に依存し、Mesa 26.3 で削除される。使わない。

**段階（案。順番と分け方は各段階の仕様で決める）：**

| 段階 | 内容 | 主な担当 |
|---|---|---|
| W-1 | DOD を完全な WDDM driver（DxgkInitialize と描画の DDI 表）に作り替える。表示の経路（VidPN、画面）はいまのものを残す。最初に「UMD がない、または最小の UMD で起動して画面が出るか」を確かめる。GPU の起動は StartDevice の後の session（P-1）を使う | DXGK 側：私 |
| W-2 | VidMm のメモリモデル：GpuMmu として SMMU の page table の形を VidMm に記述する。segment、allocation、BuildPagingBuffer（CP による fill と copy）、root page table の切り替え | SMMU / CP：ユーザー、DXGK 側：私 |
| W-3 | 投入と完了：SubmitCommand、IRQ 332 による fence の割り込みと DPC、preemption の宣言、TDR からの戻り（GPU の reset と再起動） | CP / GMU：ユーザー、DXGK 側：私 |
| W-4 | present：blt（P-2 の IB）と flip（MDP の scanout 先の切り替え。MDP は apps 側の SMMU を通る） | 分担は仕様で決める |
| W-5 | UMD の最小形：D3D11 DDI の device、resource、clear、copy、present。DWM が起動すること | 私 |
| W-6 | shader：DXBC → SPIR-V → NIR → ir3、Turnip の pipeline | 私 |
| W-7 | 電源と周波数：GMU の perf level、idle 時の電源 OFF、D3 との行き来 | ユーザー |

**危険：**
- W-1 で UMD がないと、DWM が起動せず画面が黒くなるかもしれない。最初の実機試験はこの確認だけにし、戻せる形（DriverVer と INF の切り替え）で行う。
- 完全な WDDM driver の失敗は、DOD よりも画面を巻き込みやすい。W-1 から W-3 では、GPU の経路を Device Parameters で切れるようにしておく。

#### 9.21.71 P-2 の実機結果（v85、成功、2026-11-14）

v34-akat で再起動した後、v85（20.0.2.85）を配置し、Probe 0xBFFFFE80 + Probe2 4095 で restart-device を 1 回行った。約 3 分 30 秒、desktop を GPU の present で動かし、もう一度 restart-device で止めた。`EpiFastPresent` = 1、`EpiGpuPresentVerify` = 1（既定）。

**判定：** `GpuPresent` の Checks = **0x3F**、P-1 の `GpuSession` の Checks も **0x3F**。

| 項目 | 値 |
|---|---|
| 引き継ぎ | restart から約 50 秒。引き継ぎ時の `GpuSessionStep` は 0x2310（すでに present の処理中） |
| FB region | IOVA 0x72000000、0x9E4000 B、PA 0xE1000000、Mapped 1 |
| 自己試験 | 3 chunk、`SelfBad` = 0 / 0（型も退避値も完全に一致）、SelfStatus 0 |
| present | 1253 回すべて GPU（CPU の経路 0 回、理由別もすべて 0。move のある present は 1 回も来なかった） |
| rect / chunk / 画素 | 4004 rect、13339 chunk、237,006,046 画素（全画面の約 91 枚分） |
| 失敗 | GpuFail 0、FailRequests 0、VerifyBad 0、Disabled 0、Abandoned 0、AllocRetries 0 |
| 同時の chunk | MaxChunksInFlight 2、MaxChunkBytes 98304（96 KB） |
| 時間 | 1 present の平均 38.4 ms、最大 731 ms、source を握る最大 294 ms（確かめの読み返しを含む） |
| 通し番号 | Seq 14888（heartbeat 1599 + chunk 13345 などを共有） |
| 止め方 | StopCause 1（StopDevice）、StopLatency 432 ms、Teardown 0、KeepCx 0、StopTimeout なし |
| allocator | LiveBytes 1088、FailCount 0 |
| heartbeat | 1599 回すべて完了、すべて StartDevice の後 |

**読み取れること：**
- GPU は SMMU を通して画面全体に正しく書ける。1253 回の present を、毎回 CPU で画面を読み返して 32 bit で比べ、1 画素も違わなかった。
- present と GPU の完了の順序、source の寿命（source を読み終えてから present を返す）、heartbeat との番号の共有、同時 2 chunk は、実機で問題がなかった。
- 遅い。1 present の平均 38 ms は、CPU で画面に直接写すより遅いと考えられる（この run では CPU の経路が 0 回で、同じ条件の比較はない）。CPU による staging への写し、chunk ごとの完了待ち、書き込み結合の画面の読み返し（確かめ）が主な原因と考えられる。目標 B（§9.21.70）では P-3 を行わないので、ここは最適化しない。
- DWM は、この構成では move を 1 度も送らなかった。

**次：** P-2 で段階 3 の present の接続は終わり。目標 B の W-1（完全な WDDM driver への作り替え）の仕様に進む。

#### 9.21.72 W-1：DOD を完全な WDDM driver に作り替える（W-1a 実装済み、v86、実機の結果は 9.21.73）

**目的：** Epinephrine を、表示専用（`DxgkInitializeDisplayOnlyDriver`）から、表示と描画を持つ完全な WDDM driver（`DxgkInitialize`）に作り替える。W-1 では GPU のハードウェアに触らない。

- 描画の engine は CPU で真似る（W-1a では paging buffer だけを CPU で実行する）。
- 表示は、いまと同じく UEFI が用意した画面（PA 0xE1000000）に CPU で写す。flip を受けたら primary を画面に写す（CPU scanout）。
- W-1 で確かめたいのは次の 3 つ：
  - dxgkrnl が Epinephrine を完全な driver として受け入れること。
  - UMD がない状態で Windows（特に DWM）がどう振る舞うか。
  - 失敗したときに、いつでも DOD に戻せること。
- GPU（P-1 / P-2 の session）は、W-3 で engine を CP に差し替えるまで、完全な driver の側では使わない。

**手本：** Microsoft の graphics-driver-samples の render-only-sample（ROS、MIT、Microsoft 著作、commit de4a216）の `roskmd` から、DDI の形を取り込んだ（ユーザーの決定「コードを取り込む」）。

- 取り込んだもの：DDI の表、QueryAdapterInfo の caps と segment、device / context / allocation、BuildPagingBuffer の記録の形、DMA の完了通知の形。
- 取り除いたもの：VC4 のハードウェア、WPP の trace、ACPI と電源の component、表示の部分（Vc4Display）。
- 出自は `src/epinephrine/UPSTREAM.md`、全文は `LICENSE-ROS-MIT.txt`。
- 新しいファイルは `epi_wddm.cxx` / `epi_wddm.hxx`。

**切り替え（DOD に戻す道を残す）：**
- DriverEntry で、service の key（`Services\Epinephrine`、`EpiSoftVsync` と同じ key）の `EpiWddmMode`（DWORD、既定 0）を読む。
  - 0：いまの DOD（`DxgkInitializeDisplayOnlyDriver`）。
  - 1：完全な driver（`DxgkInitialize`）。次の読み込みでも完全な driver のまま。
  - 2：今回の読み込みだけ完全な driver。DriverEntry が値を 0 に戻し、`ZwFlushKey` で disk に書いてから登録する。0 に戻せなかったときは DOD として登録する。
- 2 を使うので、完全な driver で bugcheck（0x119 など）が起きても、次の起動は DOD になる（起動の繰り返しを防ぐ）。
- 完全な driver では VSync が必須なので、`EpiSoftVsync` を強制的に 1 にする（mode の周波数もそれに従う、bdd_dmm.cxx の規則）。
- 同じ sys で両方を持つ。表示の DDI（VidPN、mode、child、電源）の実装は共通にする。
- 完全な driver では EpiGpuProbe（GPU の session）を呼ばない。

**DDI：**
- **DOD から引き継ぐもの（同じ関数）：** AddDevice、StartDevice、StopDevice、RemoveDevice、DispatchIoRequest、InterruptRoutine、DpcRoutine、QueryChildRelations、QueryChildStatus、QueryDeviceDescriptor、SetPowerState、ResetDevice、Unload、QueryInterface、ControlInterrupt、SetPointerPosition、SetPointerShape、IsSupportedVidPn、RecommendFunctionalVidPn、EnumVidPnCofuncModality、SetVidPnSourceVisibility、UpdateActiveVidPnPresentPath、RecommendMonitorModes、GetScanLine、QueryVidPnHWCapability、StopDeviceAndReleasePostDisplayOwnership、SystemDisplayEnable、SystemDisplayWrite。
  - ControlInterrupt は、完全な driver では `DXGK_INTERRUPT_CRTC_VSYNC` を受け付ける（DOD では DISPLAYONLY_VSYNC）。
  - VSync の報告（SW / HW VSync とも）は、完全な driver では `DXGK_INTERRUPT_CRTC_VSYNC` で、PhysicalAddress に「画面に写し終えた primary の address」を入れる。
- **包むもの：** CommitVidPn。DOD の CommitVidPn を呼ぶ前後で、CPU scanout と同じ lock（ScanLock）を取る（commit が画面の map を外して付け直すため）。
- **新しく持つもの（epi_wddm.cxx）：** QueryAdapterInfo、CreateDevice / DestroyDevice、CreateContext / DestroyContext、CreateAllocation / DestroyAllocation / DescribeAllocation / GetStandardAllocationDriverData、OpenAllocation / CloseAllocation、Render、RenderKm、Present、Patch、SubmitCommand、BuildPagingBuffer、PreemptCommand、QueryCurrentFence、ResetFromTimeout、RestartFromTimeout、Escape、CollectDbgInfo、GetNodeMetadata、SetPalette、SetVidPnSourceAddress。
- 登録しないもの：WDDM 2.0 の DDI（GetNodeMetadata 以外）、engine の reset、電源の component、CancelCommand、PresentDisplayOnly。

**caps と segment（ROS と同じ形、WDDM 1.3、GPU の VA なし）：**
- `Version = DXGKDDI_INTERFACE_VERSION`、WDDMVersion は 1.3。DOD と ROS も、古い WDDMVersion をこの Version で宣言している。
- GPU の VA は宣言しない。Turnip は固定の GPU VA を前提にしているので、W-2 で WDDM 2.x の GpuMmu に上げる（そのときに caps を変える）。
- DRIVERCAPS：
  - flip：FlipOnVSyncMmIo、MaxQueuedFlipOnVSync 1、FlipOnVSyncWithNoWait、FlipIndependent、SupportDirectFlip。
  - present：SupportSoftwareDeviceBitmaps、NoScreenToScreenBlt、NoOverlapScreenBlt、MaxTexture の shift 3。
  - SupportNonVGA、SupportSmoothRotation。
  - 3D の node は 1 つ。SchedulingCaps は MultiEngineAware と PreemptionAware。preemption の粒度は DMA buffer 単位。
  - 立てないもの：CancelCommandAware、engine ごとの TDR、CrossAdapterResource、実行時の電源管理。
- segment は 2 つ：
  - segment 1：aperture。base 0xC0000000、4 MB（1024 page）、CacheCoherent、CpuVisible（ROS と同じく形だけで、map はしない）。DMA buffer と paging buffer はここに置く。
  - segment 2：video memory。StartDevice で `MmAllocateContiguousMemorySpecifyCache`（MmCached）で取った連続の system memory。128 MB から半分ずつ 32 MB まで試す。0 で埋める。CpuVisible、CacheCoherent、DirectFlip。CpuTranslatedAddress はその PA。StopDevice で返す。
- DMA buffer と paging buffer は 1 page。allocation の list は 64、patch の list は 128（GDI の context は既定の大きさ）。
- UMDRIVERPRIVATE は `EPI_UMD_ADAPTER_INFO`（magic、version、WDDM version、video memory の大きさ）を返す。HISTORYBUFFERPRECISION は 64 bit。
- 知らない QueryAdapterInfo の種類は NOT_SUPPORTED を返し、`QaiUnknown*` に記録する。DISPLAY_DRIVERCAPS_EXTENSION は DOD の実装に渡す。

**allocation：**
- CreateAllocation は、private data が `EPI_ALLOC_DESC`（magic 'EPAC'）の大きさと magic に合うものだけを受け付ける。合わないものは STATUS_INVALID_PARAMETER にして `AllocBadData` を数える（W-1a には UMD がないので、標準の allocation だけが来る見込み）。
- 置き場所は segment 2 だけ。shared と primary は CPU から見えない（ROS と同じ）、それ以外は CPU から見え、cached。eviction の segment はない。
- GetStandardAllocationDriverData：shared primary、shadow、staging を 32 bpp だけ受ける（pitch は幅 × 4）。GDI の surface は NOT_SUPPORTED（GDI の加速は宣言しない）。
- resource の object は、ROS と同じく `Flags.Resource` で hResource がないときに作る。

**CPU engine（W-1a）：**
- Render / Present は、DMA buffer に何も書かず、DMA buffer の private data に「種類（render 1、paging 2、present 3）と CPU の address」だけを書く。Patch は何もしない（allocation の address を参照する command がまだない）。
  - Render で command が空でなかったら `RenderNonEmpty` を数える。present は flip / blt / color fill / その他に分けて数える。
- BuildPagingBuffer：
  - FILL と TRANSFER は、引数の構造体を DMA buffer に写し（ROS と同じ）、worker が後で CPU で実行する。範囲は segment 2 の大きさと MDL の大きさで確かめ、外れたら `PagingError` を数えて飛ばす。
  - TRANSFER の TransferOffset は ROS と同じく使わず、0 でなければ `PagingXferOffset` を数える。
  - MAP / UNMAP_APERTURE_SEGMENT は、aperture の page の表（PFN の配列）に記録するだけ。DISCARD_CONTENT は何もしない。
- SubmitCommand（DISPATCH_LEVEL）は、64 個の queue に積んで worker を起こす。queue が満ちていたら `QueueFull` を数え、fence は戻らない（dxgkrnl の timeout で回復する）。
- worker は system thread で、event（1 秒の timeout）を待つ：
  1. preempt が待っていれば、`DXGK_INTERRUPT_DMA_PREEMPTED`（最後に完了した fence と一緒に）を報告する。
  2. queue から 1 つ取り出して実行し、reset されていなければ `DXGK_INTERRUPT_DMA_COMPLETED` を報告する。
  - 報告は `DxgkCbSynchronizeExecution` の中で DxgkCbNotifyInterrupt と DxgkCbQueueDpc を呼ぶ。DPC は DOD と同じく DxgkCbNotifyDpc を呼ぶ。
- PreemptCommand は、まだ始まっていない DMA buffer を捨て、preempt を worker に頼む（DMA buffer の境目での preemption）。
- ResetFromTimeout は queue を捨て、世代を進める（実行中のものの完了は報告しない）。RestartFromTimeout は成功を返す。QueryCurrentFence は最後に完了した fence を返す。

**表示（flip と CPU scanout）：**
- SetVidPnSourceAddress（DIRQL まで）は、seqlock（書いている間は奇数）で source、segment、address と、allocation の幅、高さ、pitch を記録し、DPC を queue する。DPC は worker を起こす。
- worker は、記録が新しければ、ScanLock（PASSIVE_LEVEL の mutex として使う event）を取って、segment 2 の primary を UEFI の画面（`m_CurrentModes[src].FrameBuffer.Ptr`）に行ごとに写す（幅、高さ、pitch は小さい方）。
- 写し終えたら、その address を VSync の `CrtcAddress` に入れる。次の VSync の報告で flip が完了する。
- primary が segment 2 以外にあるとき、または画面が map されていないときは写さず、`ScanSkipped` を数える（address の報告はする）。

**UMD：** W-1a では UMD を登録しない。W-1a の実機で次を確かめてから、W-1b（何もしない最小の UMD を置くか）を決める。
- adapter が D3D から見えるか。
- DWM が何を使って合成するか（Microsoft Basic Render にずれるか、起動しないか）。
- 画面とロック画面が出るか。
- UMD がないので、present と flip は起きない見込み。そのときは bit3 が 0 になるが、失敗ではなく観測として扱う。

**診断：**
- EpiDiag `WddmMode`：どちらの mode でも StartDevice が書く。`WddmStartStatus`：完全な driver の StartDevice が書く。
- EpiDiag `WddmTrace`（REG_BINARY、全部 ULONG、`EPI_WDDM_TRACE` の順）：worker が、変化があれば 1 秒ごとに書き、StopDevice の時にも書く。
  - version、mode、start の status、video memory の大きさと PA、書いた回数。
  - DDI ごとの呼ばれた回数（27 個）。
  - 失敗の数、最後に失敗した DDI と NTSTATUS。QueryAdapterInfo の種類の bit、知らない種類の数と最後の値。
  - present（blt / flip / color fill / その他 / 完了）、render（完了 / 空でない）。
  - paging（buffer、fill、transfer、TransferOffset、discard、map、unmap、その他、error）。
  - allocation（生きている数、最大、生きている byte、primary / shadow / staging、private data の不正）。
  - fence（最後に積んだもの、最後に完了したもの）、DMA の完了、preempt、QueueFull、通知の失敗、準備の error、reset。
  - flip（数、allocation なし、写した数、写さなかった数、写すのにかかった最大の μs、最後の segment と address）、VSync の報告の数。
- 読むのは scratchpad の `tools/decw1.py`。

**実機での確かめ方：**
1. v86 を配置する（`EpiWddmMode` は 0 のまま）。DOD として今までどおり動き、EpiDiag `WddmMode` が 0 であることを確かめる（回帰の確認）。
2. `Services\Epinephrine\EpiWddmMode` = 2 にして restart-device する。
3. 約 30 秒待ち、WinRM から次を集める：EpiDiag（`WddmMode`、`WddmStartStatus`、`WddmTrace`）、`Get-CimInstance Win32_VideoController`、`dxdiag /t` の結果、dwm の process、event log の display と dxgkrnl の項目。
4. 目で見て、画面が出ているか、操作できるかをユーザーに確かめてもらう。
5. もう一度 restart-device する（値はもう 0）。DOD に戻り、`WddmMode` が 0 で、最後の `WddmTrace`（StopDevice で書いたもの）が残っていることを確かめる。

**判定（decw1.py が計算する）：**
- bit0：完全な driver として登録した（`WddmTrace` があり、mode が 1 か 2）。
- bit1：StartDevice が成功した（`WddmStartStatus` = 0、DRIVERCAPS が問われた）。
- bit2：VidPN が commit され、primary が作られた（CommitVidPn > 0、AllocPrimary > 0）。
- bit3：present か flip が 1 回以上 CPU engine で完了した（PresentDone > 0 または ScanCopies > 0）。
- bit4：fence の取りこぼしと TDR がない（Resets、QueueFull、NotifyFail、PagingError が 0、最後に積んだ fence = 最後に完了した fence）。
- bit5：DOD に戻せた（2 回目の restart-device の後、`WddmMode` = 0、display の device が動いている）。
- UMD がないときの DWM の振る舞いは、判定ではなく観測として記録する。

**危険：**
- 完全な driver は dxgkrnl の確かめが DOD より厳しい。必須の DDI や caps が欠けると、DriverEntry か StartDevice が失敗し、画面が出ない。対策は `EpiWddmMode` = 2 の一回だけの切り替え。
- UMD がないと、DWM が起動しないか、ロック画面が出ないかもしれない。画面は commit の BlackOutScreen で黒くなる見込み。回復は WinRM からの restart-device。
- W-1 では GPU を使わないので、GPU の hang による危険はない。GX を on にしないので、実行の前の再起動は要らない。

**分担：** W-1 は DXGK の側だけで、SMMU / GMU / GX / CP には触らないので、私が書いた。

### 9.21.73 W-1a の実機の結果（v86）

**手順：** §9.21.72 の手順のとおり、v86 を配置して、`EpiWddmMode` = 0 → 2 → 0（自動で戻る）と切り替えた。GX は on にしていない。

**結果：**
- **回帰の確認（mode 0）：** DOD として今までどおり動いた。20.0.2.86、1080x2400@60、`WddmMode` = 0。
- **mode 2：**
  - DriverEntry は完全な driver として登録した。`EpiWddmMode` は 0 に戻っていた（一回だけの切り替えが働いた）。
  - StartDevice は成功した。`WddmStartStatus` = 0、video memory は 128 MB（PA 0x2307E9000）。
  - dxgkrnl は QueryAdapterInfo を 1 回（DRIVERCAPS だけ）呼んだあと、device を止めた。device は Code 43（`CM_PROB_FAILED_POST_START`）になり、表示は Microsoft Basic Display Driver に移った。
  - QUERYSEGMENT3 も、ほかの DDI（CreateDevice、CommitVidPn など）も呼ばれていない。DDI の失敗は 0。
  - DxgKrnl-Admin の log と Kernel-PnP の log には、この時の項目がない。
- **mode 0 に戻す：** 2 回目の restart-device で DOD に戻った（`WddmMode` = 0、device は OK）。

**判定：** bit0 = 1、bit1 = 1、bit2 = 0、bit3 = 0、bit4 = 1、bit5 = 1（Checks 0x33）。bit2 と bit3 が 0 なのは、dxgkrnl が DRIVERCAPS の直後に止めたためである。

**原因の見立て（確かめていない）：**
- 登録の `Version` は `DXGKDDI_INTERFACE_VERSION`（この WDK では WDDM 3.2）で、DRIVERCAPS の WDDMVersion は 1.3、GPU の VA は宣言していない。
- WDDM 2.0 以降の DDI version で登録した完全な driver は、GPU の VA（GpuMmu か IoMmu）を持つ前提なので、DRIVERCAPS の時点で受け入れられなかったと考える。ROS は WDDM 2.0 より前の dxgkrnl で動いていたので、同じ組み合わせが通っていた。
- driver 全体を `DXGKDDI_INTERFACE_VERSION` = 0x4002（WDDM 1.3）で compile してみたが、通らない。DOD の部分が新しい定義（`DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION`、回転の `Offset0`）を使っているためである（試しただけで、元に戻した）。

**次の候補：**
- (a) dxgkrnl の ETW を取りながら mode 2 をもう一度動かし、止めた理由を確かめる。
- (b) W-2（WDDM 2.x、GpuMmu）を前倒しして、W-1 と一緒にする。Turnip は GPU の VA を前提にしているので、いずれ必要になる。
- (c) 完全な driver の部分だけを WDDM 1.3 で動かす（DOD の新しい機能を条件付きにするか、別の sys にする）。

### 9.21.74 W-1b：必須の DDI を揃え、WDDM 2.6 と GpuMmu（CPU で真似る）を加える（文章仕様、v87）

**目的：** v86 で dxgkrnl が DRIVERCAPS の直後に止めた原因を切り分ける。そのうえで、W-2（WDDM 2.x、GpuMmu）を W-1 と一緒に進める（ユーザーの決定、候補 (b)）。W-1b でも GPU のハードウェアには触らない。

**v86 のあとに分かったこと：**
- ROS（roskmd）は、WDDMVersion を 1.3 と宣言していても、次の DDI をすべて登録していた。W-1a ではこれらを落としていた。
  - 対象：QueryDependentEngineGroup、QueryEngineStatus、ResetEngine、CancelCommand、SetPowerComponentFState、PowerRuntimeControlRequest、SubmitCommandVirtual、CreateProcess、DestroyProcess、CalibrateGpuClock、SetStablePowerState、NotifyAcpiEvent、ControlEtwLogging。
  - DRIVERCAPS で `SupportPerEngineTDR` = 1 も立てていた。
- 同じ repo（MIT）の compute-only-sample（COS、coskmd）は、出荷時の設定では GPU の VA を使っていない（`COS_GPUVA_SUPPORT` = 0）。DDI の version を WDDM 2.6、WDDMVersion を 2.6 とし、segment を QUERYSEGMENT4 で報告している。
  - したがって「WDDM 2 以降は GPU の VA が必須」という §9.21.73 の見立ては、たぶん違う。
  - COS の GPU VA の部分（`COS_GPUVA_SUPPORT` = 1）は中身のない stub で、PTE の walk も実装されていない。形だけを手本にする。
- MCDM の実装の指針（learn.microsoft.com）の必須の DDI の一覧も、ROS の表とほぼ同じである。
- `DXGKQAITYPE_WDDMDEVICECAPS` は、AddDevice のあと、StartDevice の前に問われる。W-1a は StartDevice の前の QueryAdapterInfo をすべて `STATUS_DEVICE_NOT_READY` で返し、trace にも残していなかった。
- 有力な原因は、必須の DDI が欠けていたこと（dxgkrnl は DDI の表を DRIVERCAPS のあとで確かめる、と考える）。WDDMVERSION と DDI の version の組み合わせのほうは、可能性が下がった。

**切り替え：** service の `EpiWddmProfile`（DWORD、既定 2）。DriverEntry で読み、mode 1 / 2 のときだけ使う。

| profile | WDDMVersion | segment の報告 | GPU の VA | 確かめること |
|---|---|---|---|---|
| 0 | 1.3 | QUERYSEGMENT3（W-1a と同じ） | なし | ROS と同じ DDI の表で、v86 の失敗が消えるか |
| 1 | 2.6 | QUERYSEGMENT4 | なし（COS と同じ） | WDDM 2.6 の物理アドレスの形が通るか |
| 2 | 2.6 | QUERYSEGMENT4 | GpuMmu（CPU で真似る） | W-2 の形が通るか |

- `EpiWddmVersion`（DWORD、既定 0）が 0 でなければ、profile の WDDMVersion をその値で置き換える（例：0x2000 = 2.0）。build し直さずに試すためである。
- 実機では、profile 2 → だめなら 0 → 1 の順に、一回だけの mode 2 で試す。

**DDI（すべての profile）：**
- ROS が登録していて W-1a が落とした DDI を、ROS と同じ意味で足す。
  - QueryDependentEngineGroup：mask 0（ROS と同じ）。
  - QueryEngineStatus：Responsive = 1。
  - ResetEngine：queue を捨てる（ResetFromTimeout と同じ）。`LastAbortedFenceId` は最後に積んだ fence、完了の fence もそれにそろえる（COS と同じ）。
  - CancelCommand：`STATUS_NOT_IMPLEMENTED`（`CancelCommandAware` は立てないので呼ばれない）。
  - SetPowerComponentFState、PowerRuntimeControlRequest：電源の component は 0 個なので、呼ばれたら数えて `STATUS_SUCCESS` / `STATUS_NOT_SUPPORTED` を返す。
  - CalibrateGpuClock：GPU の clock を CPU の QPC とする（GpuFrequency = QPC の周波数、両方の counter = QPC）。
  - SetStablePowerState：何もしない。
  - NotifyAcpiEvent：`AcpiFlags` = 0 で成功を返す。ControlEtwLogging：何もしない。
- DRIVERCAPS に `SupportPerEngineTDR` = 1 を足す。
- QueryAdapterInfo は、StartDevice の前でも `DXGKQAITYPE_WDDMDEVICECAPS` に答える（profile の WDDMVersion）。ほかの型は、StartDevice の前は `STATUS_NOT_SUPPORTED` を返す。StartDevice の前に問われた型は global に記録し、StartDevice で trace に移す。

**DDI（profile 1 / 2）：**
- QUERYSEGMENT4：segment は W-1a と同じ 2 つ（1 = aperture、2 = video memory）。`PagingBufferSegmentId` = 0（物理的に連続した system memory、COS と同じ）。descriptor の間隔は `SegmentDescriptorStride`（0 なら構造体の大きさ）。
- NUMPOWERCOMPONENTS：0。
- FormatHistoryBuffer：history buffer を書かないので `STATUS_NOT_SUPPORTED`（呼ばれたら数える）。

**GpuMmu（profile 2）：**
- caps：DRIVERCAPS の `MemoryManagementCaps.VirtualAddressingSupported` = 1、`GpuMmuSupported` = 1。GetNodeMetadata の `GpuMmuSupported` = TRUE。
- DDI：CreateProcess / DestroyProcess（小さな object を作るだけ）、GetRootPageTableSize、SetRootPageTable、SubmitCommandVirtual。
- GPUMMUCAPS：
  - `PageTableUpdateMode` = CPU_VIRTUAL。
  - `VirtualAddressBitCount` = 36、`PageTableLevelCount` = 3。
  - flag は `CacheCoherentMemorySupported` だけ。`LeafPageTableSizeFor64KPagesInBytes` = 0（64 KB の page は使わない）。
- PAGETABLELEVELDESC：
  - level 0 が leaf、level 2 が root（WDK の説明のとおり）。
  - 3 段とも、index は 8 bit（256 個）、page table は 4 KB、alignment は 4 KB。
  - 置き場所は segment 0（system memory）。CPU_VIRTUAL では local の segment に置けず、system memory の page table は 4 KB までと決まっているためである。
- **page table の中身は、driver だけが使う形にする。** 各 entry には、VidMm から渡された `DXGK_PTE`（16 byte）をそのまま書く。これは GPU の SMMU の形式ではない。W-3 で実の SMMU の page table に替えるときの形式と書き方は、ユーザーが決めて書く。
- UPDATE_PAGE_TABLE：
  - BuildPagingBuffer の中で、`PageTableAddress.CpuVirtual` に CPU で書く（COS と同じ）。
  - `Repeat` のときは、同じ entry を繰り返して書く。
  - 範囲は `StartIndex` + `NumPageTableEntries` ≤ 256 を確かめる。
- FLUSH_TLB：TLB はないので数えるだけ。
- VIRTUAL_FILL、VIRTUAL_TRANSFER：
  - paging buffer に記録し、worker で実行する。
  - GPU の VA は、submit した context の root（SetRootPageTable で記録したもの）から CPU で引く。
  - entry の segment ごとの扱い：
    - segment 0：system memory の PFN。
    - segment 1（aperture）：W-1a の aperture の表で PFN に直す。
    - segment 2（video memory）：video memory の先頭からの offset。
  - system memory の page と page table は、1 page の MDL に PFN を入れて、その都度 map する。
  - 引けない entry（Valid でないなど）は `PagingError` と `VaWalkFail` に数え、その操作をやめる。
- COPY_PAGE_TABLE_ENTRIES、NOTIFY_RESIDENCY、UPDATE_CONTEXT_ALLOCATION、SIGNAL_MONITORED_FENCE、そのほかの操作：W-1b では数えるだけ（UMD がないので起きない見込み）。
- SubmitCommandVirtual：
  - SubmitCommand と同じ queue に積む（private data に CPU の address がある paging buffer は実行する）。
  - UMD の DMA buffer は、W-1a と同じく何もせずに完了する。

**診断（trace の version 2）：** decw1.py も version 2 に合わせる。追加する項目は次のとおり。
- profile、WDDMVersion。
- StartDevice の前に問われた QAI の型の mask。
- 32 以上の QAI の型の mask。
- 新しい DDI の回数。
- paging の操作ごとの回数（0〜25）。
- GpuMmu の数：process の数、root の設定、page table の更新と entry の数、TLB の flush、VA の walk の失敗、VIRTUAL_FILL / TRANSFER で動かした byte 数。

**判定：** §9.21.72 の bit0〜bit5 に、次の 2 つを足す。
- bit6：profile 2 で GPUMMUCAPS と PAGETABLELEVELDESC が問われた。
- bit7：page table の更新が 1 回以上あり、VA の walk の失敗が 0。

**危険：**
- system memory の PFN を MDL で map するのは、VidMm がその page を lock している間だけ正しい。VidMm の決まりでは、page table と resident の allocation は paging の操作の間は lock されている。
- 間違った PTE を引いても、map するのは RAM の PFN だけで、GPU の register には触らない。
- 戻し方は W-1a と同じ（`EpiWddmMode` は一回だけで、自動で 0 に戻る）。

**分担：** DXGK の側だけなので、私が書く。SMMU / GMU / GX / CP には触らない。

### 9.21.75 v87 の結果と、DDI の interface version を下げる（v88）

**v87（W-1b）の結果（2026-11-14）：**
- DOD の戻り：v87 の DOD は正常。三回の試験のあとも、`-Action off` で DOD に戻った。
- profile 2 → 0 → 1 の順に、一回だけの mode 2 で試した。三つとも同じ止まり方になった。
  - DriverEntry と StartDevice は成功（WddmStartStatus 0、video memory 128 MB）。
  - StartDevice の前に問われた QAI の型：`WDDMDEVICECAPS`（29）と、最後に `PHYSICAL_MEMORY_CAPS`（34）。34 には `STATUS_NOT_SUPPORTED` を返した。
  - StartDevice のあと、dxgkrnl が問うたのは DRIVERCAPS の一回だけ。そのあと Code 43（`CM_PROB_FAILED_POST_START`）になった。
  - ほかの DDI は一度も呼ばれなかった。Checks 0x13。
- したがって、足りない DDI（§9.21.74 の第一の見立て）も、WDDMVersion（1.3 / 2.6）も、原因ではなかった。

**次の見立て：**
- `DRIVER_INITIALIZATION_DATA.Version` に、build の最新（`DXGKDDI_INTERFACE_VERSION` = WDDM 3.2 = 0x11008）を渡していた。
- ROS は WDDM 1.3（0x4002）を、COS は WDDM 2.6（0xB004）を渡している。
- DRIVERCAPS の中身は ROS とほぼ同じなので、dxgkrnl は DRIVERCAPS のあとで、interface version 3.2 の full driver に要る何かを確かめて落としている、と考える。

**変更（v88）：**
- DxgkInitialize に渡す version を profile で決める。profile 0 は 0x4002、profile 1 と 2 は 0xB004。
- service の `EpiWddmDdiVersion`（DWORD、既定 0）が 0 でなければ、その値で置き換える。
- 構造体は build の最新の形のままである。dxgkrnl は渡された version の範囲しか読まないので、それより新しい DDI の欄は無視される。
- driver が使う DXGKRNL の callback は、どれも WDDM 1.2 からあるもの（`DxgkCbAcquirePostDisplayOwnership` など）なので、低い version でも呼べる。
- trace の version を 3 にし、最後に `DdiVersion` を足した。decw1.py も合わせた。

**実機：** profile 2 → 0 → 1 の順に、v87 と同じ手順で試す（GX は点けないので再起動は要らない）。

**v88 の結果（profile 2）と v89：**
- interface version を 0xB004 にすると、StartDevice の前に問われる型は `WDDMDEVICECAPS` だけになった（34 は WDDM 2.9 からの型なので問われない）。
- DRIVERCAPS は、こちらが `STATUS_BUFFER_TOO_SMALL` を返して失敗した。
  - dxgkrnl は、渡した interface version のときの `DXGK_DRIVERCAPS` の大きさで問う。
  - driver は build の最新（3.2）の大きさを要求していた。
- v86 / v87 では DRIVERCAPS は成功していた。つまり 3.2 のときは、DRIVERCAPS のあとの別の確かめで落ちていた。interface version を下げたことで、dxgkrnl の進み方は変わった。
- v89：DRIVERCAPS と GPUMMUCAPS は、手元の構造体を埋めてから、問われた大きさの分だけ写す。最小の大きさは、それぞれ `WDDMVersion`、`PageTableLevelCount` の欄までとする。
- 問われた大きさを trace に残す（trace の version 4、`DriverCapsSize` と `GpuMmuCapsSize`）。

### 9.21.76 v89 の結果と、UMD の名前で adapter が起きた（v90）

**v89 の結果（2026-11-14）：**
- DRIVERCAPS は三つの profile とも成功した。問われた大きさは、profile 0 が 552 byte、profile 1 / 2 が 584 byte。
- それでも、その直後に Code 43 になった。driver の DDI はほかに一つも呼ばれず、DxgKrnl-Admin と System のイベントログにも記録はなかった。

**原因：UMD の名前がなかった。**
- ROS と COS の INF は、どちらも `HKR,,UserModeDriverName,%REG_MULTI_SZ%,…`（4 つ）を書いている。Epinephrine の INF は DOD 用なので、この値がなかった。
- phone の driver の software key（`Control\Class\{4d36e968-…}\0001`）に、まだない仮の名前 `epiumd.dll` を 4 つ手で足した。そのうえで profile 2 を一回試すと、device は OK のまま起きた。
- そのとき dxgkrnl がしたこと：
  - QAI を 15 回問うた。型は DRIVERCAPS、HISTORYBUFFERPRECISION、QUERYSEGMENT4、GPUMMUCAPS（大きさ 24）、PAGETABLELEVELDESC、PHYSICALADAPTERCAPS、DISPLAY_DRIVERCAPS_EXTENSION、QUERYCOLORIMETRYOVERRIDES、DISPLAYID_DESCRIPTOR、ADAPTERPERFDATA_CAPS、GPUVERSION、47。答えなかった型は 6 回。
  - DDI の呼び出し：GetNodeMetadata、CreateDevice / DestroyDevice（2 回）、CreateContext、CreateProcess、SetRootPageTable（1 回、segment 0）、UPDATE_PAGE_TABLE（67 回）、SubmitCommandVirtual（32 回、すべて paging）。
  - fence は 32 個とも返った（LastSubmitFence = LastDoneFence = 32）。
  - CommitVidPn は呼ばれず、表示は Basic Display のままだった。DWM は再起動しなかった。
  - Checks 0xC3（bit0、bit1、bit6、bit7）。
- 問題：paging buffer は 32 個とも、worker の最初の確かめで `PagingError` になった。page table の更新は一つも実行されていない（PtEntries 0）。bit7 は PtUpdates を数えただけで立ったので、当てにならない。
  - 見立て：paging buffer が新しいかどうかを `DmaSize` == PagingBufferSize だけで見ていた（ROS と同じ）。WDDM 2 の VidMm が別の大きさを渡すと、private data に buffer の記録が残らない。
- `-Action off` で DOD に戻った。値を足したままでも DOD は正常だった。

**変更（v90）：**
- INF：`Epinephrine_Inst` の AddReg に `UserModeDriverName`（`epiumd.dll` を 4 つ）を足した。DOD のときは使われない。UMD はまだないので、DLL の中身は W-3 以降の作業になる。
- BuildPagingBuffer：次のどれかのとき、新しい buffer として記録する。
  - `DmaSize` == PagingBufferSize。
  - private data の magic、または種類が paging でない。
  - 今の位置が、記録された buffer の範囲の外にある。
- trace の version 5：新しい paging buffer の数とそのときの `DmaSize`、private data が使えなかった回数、submit の private data の大きさ、worker が buffer を捨てた理由（bit：1 種類、2 buffer なし、4 終わりが大きさを超える、8 始まりの揃え）とその値。
- 判定：bit7 は、`PtEntries` > 0 も条件に加える（decw1.py）。

**実機：** profile 2 を一回だけ試し、DOD に戻す。

### 9.21.77 v90 の結果と、paging buffer を GPU の VA で探す（v91）

**v90 の結果（2026-11-14、profile 2、INF の `UserModeDriverName` 入り）：**
- adapter は v89 の手での試験と同じく起きた（DDI の呼び出しの回数も同じ）。
- 新しい paging buffer は 2 回記録された（そのときの `DmaSize` は 65536）。private data が使えなかった回数は 0。
- しかし SubmitCommandVirtual の paging の submit は 32 回とも、private data の大きさが 0 だった（`SubmitPrivSize` 0、`SubmitPrivBad` 32）。
  - worker が buffer を捨てた理由は 1 + 2 + 4（種類、buffer なし、大きさ）。最後の submit の大きさは 9840 byte。
- つまり WDDM 2 では、paging buffer の private data は BuildPagingBuffer には渡るが、submit には渡らない。v90 の「新しい buffer の見分け方」は原因ではなかった（直したこと自体は残す）。

**変更（v91）：**
- BuildPagingBuffer の引数には、paging buffer の始まりの GPU の VA（`DmaBufferGpuVirtualAddress`）と、今の書き込み位置（`DmaBufferWriteOffset`）がある。
- そこで、呼ばれるたびに「GPU の VA → CPU の address、大きさ」を adapter の小さな表（8 個、`QueueLock` で守る）に残す。
  - CPU の始まり = `pDmaBuffer` − `DmaBufferWriteOffset`。
  - 大きさ = `DmaBufferWriteOffset` + `DmaSize`。どちらも PagingBufferSize（64 KB）を超えないときだけ残す。
- SubmitCommandVirtual の paging の submit で private data がないときは、`DmaBufferVirtualAddress` を含む buffer を表から探す。
  - submit の範囲 = その VA からの offset から、`DmaBufferSize` byte。
- page table は、v90 までと同じく paging buffer の記録を worker が順に実行して書く。paging buffer は CPU の address で読むので、page table を引く必要はない。
- trace の version 6：表に残した数、見つかった数、見つからなかった数、最後の paging の submit の GPU の VA。

**実機：** profile 2 を一回だけ試し、DOD に戻す。

**v91 の結果と v92：**
- DDI の呼び出しの回数は v90 と同じだった。ただし、表に一つも残らなかった（`PagingVaRecords` 0、`PagingVaMiss` 32）。
- 最後の paging の submit の `DmaBufferVirtualAddress` は 0x5D0 だった。segment 0 の paging buffer には GPU の VA がない。そのため BuildPagingBuffer の `DmaBufferGpuVirtualAddress` は 0 で、submit の VA は buffer の中の offset になる、と読める。v91 は VA が 0 のときに表へ残さなかった。
- 今回は 40 秒の待ちのあと、device が Code 43 になっていた（v90 は OK のままだった）。いつ変わったかは分からない。DxgKrnl-Admin のログに新しい記録はなかった。
- v92：VA が 0 でも表に残す（VA 0 の項目は、最後に BuildPagingBuffer が書いた buffer を指す）。run_w1.ps1 は、待ちのあいだ 5 秒ごとに device の状態を見て、変わった時刻を表示する。

**v92 の結果（2026-11-14、profile 2）：paging と GpuMmu の CPU での真似が動いた。**
- device は 60 秒のあいだ OK のままだった（5 秒ごとの状態は、ずっと OK）。
- paging buffer は 32 個とも、GPU の VA 0 の項目から見つかって実行された（`PagingVaHits` 32、`PagingBuffers` 32、`PagingError` 0）。
  - submit の private data の大きさは 24（表から作ったもの）。
- page table の更新は 67 回で、entry を 8736 個書いた（`PtBad` 0）。
- fence は 32 個とも返った。Reset、QueueFull、NotifyFail はどれも 0。
- Checks 0xD3（bit0、bit1、bit4、bit6、bit7）。bit2 と bit3（CommitVidPn、primary、present）は 0。
- まだ起きていないこと：
  - CommitVidPn、CreateAllocation、Present が一度も呼ばれない。表示は Basic Display（DOD）のままで、DWM は動かない。
  - CreateDevice / DestroyDevice が 2 回ずつあり、どちらもすぐ壊された。UMD（`epiumd.dll`）がないので、D3D の device を作れずに閉じた、と考える。
  - VIRTUAL_FILL / VIRTUAL_TRANSFER は来ない（allocation がまだないため）。
- `-Action off` で DOD に戻った。
- 次：表示の側で、どこまで進んで止まるかを調べる。QueryChildRelations、QueryChildStatus、IsSupportedVidPn、RecommendFunctionalVidPn などの表示の DDI の回数を trace に足す。

### 9.21.78 表示の DDI を数える（v93）

**目的：** v92 では、paging と GpuMmu は動いた。しかし CommitVidPn は呼ばれず、表示は Basic Display のままだった。表示の側で dxgkrnl がどこまで進んで止まるかを調べる。

**変更：**
- full mode の DDI の表で、DOD と共用している表示の DDI を、数える wrapper で包む。wrapper は数えてから DOD の処理（`BddDdi*`）に渡し、失敗した status を記録する。対象は次の 15 個。
  - QueryChildRelations、QueryChildStatus、QueryDeviceDescriptor、SetPowerState、ControlInterrupt、SetPointerPosition、SetPointerShape。
  - IsSupportedVidPn、RecommendFunctionalVidPn、EnumVidPnCofuncModality、SetVidPnSourceVisibility、UpdateActiveVidPnPresentPath、RecommendMonitorModes、GetScanLine、QueryVidPnHWCapability。
- QueryDeviceDescriptor の `STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA` は、EDID の終わりを示す普通の答えなので、失敗に数えない。
- IsSupportedVidPn が「支持しない」と答えた回数を数える（`VidPnUnsupported`）。
- trace の version 7：DDI の数は 58 になる（Ddi の配列が伸びるので、その後ろの欄の位置も変わる）。decw1.py も合わせた。
- 動作は変えない（数えるだけ）。

**実機：** profile 2 を一回だけ試し、DOD に戻す。

**v93 の結果（2026-11-14、profile 2）：**
- paging と GpuMmu は v92 と同じく動いた（paging buffer 32、PTE 8736、失敗 0、Checks 0xD3）。
- 表示の DDI で呼ばれたのは、QueryChildRelations 1 回、QueryChildStatus 1 回、QueryDeviceDescriptor 3 回、RecommendMonitorModes 1 回だけで、失敗は 0。
- IsSupportedVidPn、RecommendFunctionalVidPn、EnumVidPnCofuncModality、CommitVidPn、SetPowerState、ControlInterrupt は一度も呼ばれなかった。monitor を見つけたところで、VidPN を作る前に止まっている。
- device は 5 秒以内に Code 43 になった。v90 と v92 は OK のまま、v91 と v93 は Code 43 で、どちらになるかは回によって違う。イベントログには何も残らない。
- `-Action off` で DOD に戻った。

#### 9.21.79 W-1c-1：probe UMD（v94）

目的：v93 までは、UMD が無いせいで device 作成が失敗しているのかを確かめられなかった（CreateDevice / DestroyDevice が 2 回ずつ並び、そのあと Code 43）。W-1c-1 は「誰が UMD を読み、OpenAdapter のあと runtime が何を求めるか」だけを見るための、最小の UMD を入れる。描画はしない。

UMD の中身（`src/epinephrine/umd/epiumd.cpp`、MIT、rosumd の RosUmdAdapter.cpp の形に従う）：

- export は `OpenAdapter10_2`（D3D10/11）と `OpenAdapter`（D3D9）の 2 つ。D3D9 は記録して E_NOTIMPL を返す。
- `OpenAdapter10_2` は `pfnQueryAdapterInfoCb` で KMD の UMDRIVERPRIVATE（`EPI_UMD_ADAPTER_INFO`：Magic、Version、WddmVersion、VidMemBytes）を読み、記録する。そのあと adapter 関数 5 つ（CalcPrivateDeviceSize、CreateDevice、CloseAdapter、GetSupportedVersions、GetCaps）を返す。
- GetSupportedVersions は WDDM 2.6、WDDM 1.3、D3D11.1、D3D11.0 を返す。
- GetCaps は threading 0、feature level 9_1〜11_1、shader caps 0、options 0、TileBasedDeferredRenderer = TRUE、min precision 0 を返す。知らない type は data を 0 で埋めて S_OK にする。どの type が聞かれたかを見るのが目的。
- CreateDevice は引数を記録して E_NOTIMPL を返す。W-1c-1 では device を作らない。
- 呼ばれるたびに `C:\ProgramData\Epinephrine\umd.log` へ 1 行追記する（時刻、PID、exe 名、内容）。DWM などほかのユーザーでも書けるように、フォルダーは deploy のときに Everyone に変更権限を付けて作る。

パッケージ：

- `tools/build_epinephrine.ps1` は UMD（`epiumd.vcxproj`、ARM64、WindowsUserModeDriver10.0）を先に、同じ OutDir へビルドし、そのあと KMD をビルドする。KMD の vcxproj が `epiumd.dll` をパッケージに入れる。
- INF は `epiumd.dll` を DIRID 13（driver store）にコピーし、`UserModeDriverName` は v90 からのまま 4 つとも `epiumd.dll`。
- `tools/sign_epinephrine.ps1` は Epinephrine.sys、epiumd.dll、epinephrine.cat に署名する。
- DriverVer 20.0.2.94。KMD は v93 から変えていない。

見たいもの（profile 2 で 1 回、そのあと `-Action off`）：

1. umd.log が出来るか。出来なければ、dxgkrnl のあとで UMD を読む者がいない（または読み込みに失敗している）。
2. 読んだ exe（dwm.exe、LogonUI.exe、svchost など）と、OpenAdapter10_2 の Interface / Version、QueryAdapterInfo の結果。
3. GetCaps で聞かれる type の並びと、CreateDevice の Interface / Version。
4. KMD trace：v93 で並んでいた CreateDevice / DestroyDevice が、UMD の CreateDevice 失敗と時刻が合うか。Code 43 になるかどうかも v93 と比べる。

次の段（W-1c-2）は、ここで聞かれた DDI に合わせて CreateDevice を実際に作り、Present の流れまでを rosumd に沿って足す。

v94 の結果（profile 2、1 回）：

- KMD 側は v93 と同じ（Checks 0xD3、paging 32 本すべて完了、display DDI は QueryChildRelations / QueryChildStatus / QueryDeviceDescriptor ×3 / RecommendMonitorModes で止まる）。CreateDevice / DestroyDevice ×2 も同じ。device は 60 秒 OK のままだった。
- umd.log は作られなかった。フォルダーは Everyone に変更権限があり、epiumd.dll は driver store（`epinephrine.inf_arm64_*`）にあり、class key の UserModeDriverName も 4 つとも epiumd.dll。どのプロセスにも epiumd.dll は読み込まれていなかった。
- dxdiag には Basic Display だけが出る。DWM は Basic Display のままで、この adapter を開いていない。
- つまり、v93 までの CreateDevice ×2 は UMD を読んだ結果ではなく、dxgkrnl 自身（paging / システム device）のもの。UMD は「誰かが adapter を D3D で開いたとき」に初めて読まれる。DWM が開かないのは、VidPN が作られず、この adapter に出力が無いからと考えるのが自然。
- `-Action off` で DOD に戻った。

epiprobe（`tools/epiprobe/`、MIT、user mode のみ）：D3DKMTEnumAdapters2 と DXGI で adapter を列挙し、各 adapter で `KMTQAITYPE_UMDRIVERNAME` を聞き、Microsoft 以外の最初の adapter を `D3D11CreateDevice` で開く。CRT は静的リンク（phone には VCRUNTIME140 が無く、最初の版は 0xC0000135 で起動しなかった）。epiumd.dll の依存は KERNEL32 だけ。

v94 profile 2 で epiprobe を実行した結果：

- WinRM（session 0）と、コンソールのユーザーで scheduled task（interactive）から実行した場合の両方で、見えた adapter は 2 つだけだった。LUID 0xF2B9（console では sources 1、Basic Display）と 0xF308（sources 0、Basic Render）。どちらも UMD は d3d10warp.dll。
- Epinephrine の adapter は D3DKMT にも DXGI にも出ない。`HKLM\SOFTWARE\Microsoft\DirectX` にも Epinephrine の項目は作られていない（以前の qcdx の Adreno の項目が LUID 0 で残っているだけ）。
- KMD 側では、dxgkrnl は adapter を start し、CreateDevice、paging、monitor の列挙まで進めている。それでも user mode には adapter が公開されていない。UMD が読まれないのは、DWM が開かないからではなく、そもそも誰からも見えないから。
- 考えられる理由は、dxgkrnl が display 側の初期化（VidPN）を終えてから adapter を公開している、というもの。RecommendMonitorModes のあとで止まっていることと合う。
- 終わったあと `-Action off` で DOD に戻った。

#### 9.21.80 dxgkrnl の ETW：StartDevice が 0xC00000BB で終わる（v95）

v94 profile 2 で、`logman start EpiDxg -p Microsoft-Windows-DxgKrnl 0xFFFFFFFFFFFFFFFF 5 -ets` をかけたまま `-Action on` し、15 秒後に止めた（7 MB、48725 件）。phone で `tracerpt` により CSV にし、event ID と task 名は phone の `wevtutil gp Microsoft-Windows-DxgKrnl /ge /gm` から引いた（host の manifest には名前が無い）。この adapter（DXGADAPTER 0xFFFFE10CC44B8000）に関係する流れ：

1. DdiStartDevice → DdiQueryChildRelations のあと、AzureTriage「Driver returned an invalid NTSTATUS code」が 4 回。値はどれも 0xC00000BB（STATUS_NOT_SUPPORTED）。
2. ReportSegment ×3、GpuVirtualAddressAllocator、Adapter Start、NodeMetadata、システム device 2 つ、paging（UPDATE_PAGE_TABLE）。
3. DdiQueryChildStatus、DdiQueryDeviceDescriptor ×3（EDID 256 / 128 / 128 バイト）のあと、同じ AzureTriage がさらに 2 回。
4. AzureTriage「Adapter StartDevice has completed with status 0xC00000BB」。続いて FlushScheduler ADAPTER_TERMINATE、Adapter Stop、DdiStopDeviceAndReleasePostDisplayOwnership（1080×2400、pitch 4320）。画面は Basic Display に戻る。PnP 上の device は OK のまま。

invalid NTSTATUS の 6 回は、KMD trace の「QAI unknown: 6」と同じ数。STATUS_NOT_SUPPORTED を返していた type は PHYSICALADAPTERCAPS（15）、QUERYCOLORIMETRYOVERRIDES（19）、DISPLAYID_DESCRIPTOR（20）、ADAPTERPERFDATA_CAPS（26）、GPUVERSION（27）。WDDM 2.6 を名乗る adapter では、dxgkrnl はこれらに NOT_SUPPORTED を認めず、StartDevice 全体をその status で終わらせる。v86 から v94 で VidPN が作られず、adapter が user mode に出なかったのはこのため。

v95 の変更（epi_wddm.cxx の QueryAdapterInfo）：

- PHYSICALADAPTERCAPS：NumExecutionNodes 1、PagingNodeIndex 0、DxgkPhysicalAdapterHandle = DXGKRNL_INTERFACE の DeviceHandle、Flags.GpuMmuSupported は profile 2 だけ 1。profile 0（WDDM 1.3）では従来どおり答えない。
- QUERYCOLORIMETRYOVERRIDES：DXGK_COLORIMETRY を全部 0（上書きなし）。
- DISPLAYID_DESCRIPTOR：Length 0（DisplayID は無く、EDID を使う）。
- ADAPTERPERFDATA_CAPS：全部 0。
- GPUVERSION：BiosVersion "none"、GpuArchitecture "Adreno 635"。
- 出力の大きさが足りないときは、従来どおり NOT_SUPPORTED（unknown として数える）。
- DriverVer 20.0.2.95。UMD は v94 のまま。

見たいもの：AzureTriage の StartDevice 失敗が消えるか。消えれば、IsSupportedVidPn / CommitVidPn まで進むか、epiprobe に adapter が出るか、umd.log が出来るか。

v95 の結果（profile 2、ETW と epiprobe つき）：

- invalid NTSTATUS は 6 回から 1 回に減った。残りの 1 回は QueryChildRelations の直後で、KMD trace の unknown QAI も 1 件、type 47（DXGKQAITYPE_64BITONLYCAPS）。この type は DDI バージョンに関係なく聞かれる。
- それでも「Adapter StartDevice has completed with status 0xC00000BB」は残り、Adapter Stop と StopDeviceAndReleasePostDisplayOwnership も同じ。QueryDeviceDescriptor のあとの invalid NTSTATUS は消えたので、dxgkrnl は start の間で最初に記録した失敗を、最後に StartDevice の status として返していると読める。
- epiprobe の結果と umd.log は v94 と同じ（adapter は出ない）。`-Action off` で DOD に戻った。

v96：64BITONLYCAPS に DXGK_64_BIT_ONLY_CAPS の SupportsOnly64Bit = 1 で答える（UMD は ARM64 用だけ）。DriverVer 20.0.2.96。

v96 の結果（profile 2、ETW と epiprobe つき）：

- unknown QAI は 0 件。この adapter から出た invalid NTSTATUS の AzureTriage も 0 件になった。
- それでも「Adapter StartDevice has completed with status 0xC00000BB」は残る。つまり 0xC00000BB は QAI の答えから来たものではなかった（v95 の「最初の失敗を返す」という読みは外れ）。
- 最後の QueryDeviceDescriptor から StartDevice completed までの間に出た event は、PerfTrack_DMM_Hotplug_Monitor_Set_VideoMode Stop、FlushScheduler SUSPEND/RESUME の 2 組、DpiDispatchPnp（IRP_MN_QUERY_DEVICE_RELATIONS）だけだった。dxgkrnl の中で、DDI の event を出さずに NOT_SUPPORTED になっている。KMD trace の RecommendMonitorModes は成功で、表示系 DDI の失敗は 0。
- この adapter への DdiQueryInterface は GUID_DXGK_MIPI_DSI_INTERFACE だけで、not supported（DOD でも同じ）。
- epiprobe と umd.log は v94 と同じ。`-Action off` で DOD に戻った。

v96 の profile 0 と profile 1（ETW つき、手順は scratchpad の run_etw.ps1 にまとめた）：

- profile 0（WDDM 1.3、DDI 0x4002）：「Adapter StartDevice has completed with status 0」。初めて start が通った。IsSupportedVidPn 18、EnumVidPnCofuncModality 13、CommitVidPn 1、SetVidPnSourceVisibility 1、SetVidPnSourceAddress 1、CreateAllocation 2、Present 9、SubmitCommand 10、ControlInterrupt 372。Checks 0x1F。ただし GetStandardAllocationDriverData が 0xC00000BB で 27 回失敗した（AzureTriage「Driver failed to generate pPrivateDriverData buffer」）。「Failed ZwOpenFile in DxgkpGetFileVersion」も 3 回出た。epiprobe の出力は空だった（理由はまだ調べていない）。
- profile 1（WDDM 2.6、GpuMmu なし、DDI 0xB004）：profile 2 と同じく StartDevice は 0xC00000BB。GpuMmu の申告は原因ではない。
- まとめ：0xC00000BB は WDDM 2.x を名乗ったときだけ出る。dxgkrnl は monitor の Set_VideoMode のあと、WDDM 2.x だけで行う処理の中で NOT_SUPPORTED になっている。登録されていない DDI を呼ぼうとしている可能性が高い。どのバージョンから失敗するかは、Parameters の EpiWddmVersion と EpiWddmDdiVersion で絞れる。

#### 9.21.81 WDDM 2.x のバージョン絞り込みと v97

v96 のまま、profile 1 で Services\Epinephrine の EpiWddmVersion と EpiWddmDdiVersion を上書きし、ETW つきで 1 回ずつ流した（run_etw.ps1 -WddmVer -DdiVer。終わったら上書きを消して DOD に戻す）：

| WDDMVersion | DDI version | StartDevice | 備考 |
|---|---|---|---|
| 2.0（0x2000） | 0x5023 | 成功 | DXGI に「Epinephrine Display (Akatsuki)」（VidMem 128 MB、sources 1）。CommitVidPn 7、IsSupportedVidPn 171、CreateAllocation 14。OpenAllocation が 0xC0000017 で 14 回失敗。AzureTriage「WDDM2 driver calls WDDM1.x DDI!」（callback 88） |
| 2.3（0x2300） | 0x8001 | 成功 | 2.0 と同じ |
| 2.4（0x2400） | 0x9006 | 0xC00000BB | |
| 2.5（0x2500） | 0xA00B | 0xC00000BB | |

2.4 で DRIVER_INITIALIZATION_DATA に増える項目のうち、display の初期化で呼ばれそうなのは DxgkDdiQueryDiagnosticTypesSupport と DxgkDdiControlDiagnosticReporting だけ。ほかは HW scheduling 用（SetSchedulingLogBuffer、SuspendContext など）。この 2 つを NULL のままにしていたので、dxgkrnl は monitor の到着後にこれを呼ぼうとして NOT_SUPPORTED になったと考える。

2.0 / 2.3 で adapter が出たとき、epiprobe の D3D11CreateDevice は 0x887A0004（DXGI_ERROR_UNSUPPORTED）で、umd.log は作られなかった。KMTQAITYPE_UMDRIVERNAME の答えはパスの無い「epiumd.dll」で、runtime は System32 を探して見つけられない（ETW の「Failed ZwOpenFile in DxgkpGetFileVersion」と合う）。

v97 の変更：

- DxgkDdiQueryDiagnosticTypesSupport（診断の種類は 0 で返す）と DxgkDdiControlDiagnosticReporting（何もせず成功）を登録。trace v8（DDI 60 個）。
- INF の UserModeDriverName を `%13%\epiumd.dll` ×4 にした（driver store のフルパス）。
- DriverVer 20.0.2.97。

v97 の結果：

- profile 1（2.6 のまま）：StartDevice は 0xC00000BB のまま。追加した診断の DDI 2 つは一度も呼ばれなかった。予想は外れ。
- 2.3 と 2.4 で dxgkrnl が聞く QAI を比べると、2.4 で増えるのは ADAPTERPERFDATA_CAPS（26）と GPUVERSION（27）だけ。2.3 では monitor の記述子のあと、FlushScheduler の SUSPEND / RESUME が 3 組あり、そのあと QueryInterface（GPU_PARTITION、BRIGHTNESS_3、BRIGHTNESS_2、DP、DISPLAY_DIAGNOSTICS）が続いて StartDevice 0 で終わる。2.4 では 2 組のあと、すぐ 0xC00000BB で終わる。いまの候補は、この 2 つの QAI への答え（ADAPTERPERFDATA_CAPS は全部 0、GPUVERSION は BiosVersion「none」）を dxgkrnl が受け付けないこと。
- profile 2 で WDDM 2.3 に上書き：adapter は DXGI に出た。UMD のフルパスが効いて、epiumd.dll が Explorer.EXE、TextInputHost.exe、dxgiadaptercache.exe、dxdiag.exe に読み込まれた。OpenAdapter10_2 は Interface 0x000B0011、Version 0x00060000、QueryAdapterInfo 成功（Magic 'EPUM'、Wddm 0x2300、VidMem 64 MB）。そのあと GetSupportedVersions、GetCaps 130 / 128 / 129（3DPIPELINESUPPORT、THREADING、SHADER）、CloseAdapter が並ぶ。epiprobe の D3D11CreateDevice は 0x887A0020（DXGI_ERROR_DRIVER_INTERNAL_ERROR）。UMD の CreateDevice が E_NOTIMPL を返すので、ここまでは W-1c-1 の想定どおり（ただし、epiprobe の行は出力を途中で切ったため確かめていない）。KMD 側は OpenAllocation 0xC0000017 ×14 と「WDDM2 driver calls WDDM1.x DDI!」が残る。

#### 9.21.82 v98：WDDM 2.4 の QAI への答えを切り替える

9.21.81 の比較で、2.4 から dxgkrnl が追加で聞くのは ADAPTERPERFDATA_CAPS（26）と GPUVERSION（27）だけだった。v98 は、この 2 つへの答えをレジストリ値 `EpiQai24`（Services\Epinephrine、DWORD、既定 0）で切り替える。ビルドし直さずに、起動 1 回ごとに 1 つずつ試せる。

- bit 0〜3（ADAPTERPERFDATA_CAPS）：0 は全部 0（v95〜v97 と同じ）。1 はそれらしい値（MaxMemoryBandwidth 51.2 GB/s、TemperatureMax 1050、TemperatureWarning 950。温度は DXGK_ADAPTER_PERFDATA と同じ 0.1 ℃ 単位とみなす）。2 は STATUS_NOT_SUPPORTED。
- bit 4〜7（GPUVERSION）：0 は BiosVersion「none」と GpuArchitecture「Adreno 635」（v95〜v97 と同じ）。1 は BiosVersion「1.0」。2 は STATUS_NOT_SUPPORTED。3 は文字列を両方とも空にする。
- DriverVer 20.0.2.98。ほかは v97 と同じ。

試験は profile 1（WDDM 2.6）で、`run_etw.ps1 -Profile 1 -Qai24 <値>` を値ごとに 1 回ずつ流す。値は 0x01、0x10、0x11、0x22 の順。StartDevice が通った値で、原因になっている QAI と、dxgkrnl が受け付ける答えがわかる。どの値でも通らなければ、原因はこの 2 つの QAI ではない。

v98 の結果（profile 1、WDDM 2.6、EpiQai24 = 0x01、0x10、0x11、0x22）：4 回とも StartDevice は 0xC00000BB で失敗した。0x22 では QAI unknown 2（最後は GPUVERSION）が記録されており、切り替え自体は効いている。原因はこの 2 つの QAI ではない。

ETW を、除外していた Profiler イベント（105 / 106）も含めて並べ直すと、失敗する位置は次のとおり：

- 2.3 と 2.6 は DdiUpdateMonitorLinkInfo まで同じ。
- そのあと Profiler 1009 で囲まれた FlushScheduler が、2.3 では RESUME、SUSPEND、RESUME、SUSPEND、RESUME の順に並び、QueryInterface GPU_PARTITION（「GPU virtualization initialization」）へ進む。
- 2.6 では RESUME、SUSPEND、RESUME の直後に「Adapter StartDevice has completed with status 0xC00000BB」で終わる。その間、ドライバーの DDI は 1 つも呼ばれていない。
- DxgKrnl-Admin と DxgKrnl-Operational のイベントログには何も残っていない。

dxgkrnl は、ドライバーに何も聞かずに、それまでの答え（caps や DDI 表）から NOT_SUPPORTED を決めていることになる。次は、WDDMVersion（DRIVERCAPS）と DDI の Version（DRIVER_INITIALIZATION_DATA）を別々に上書きし、どちらが失敗を決めているかを分ける。

分けた結果（v98、profile 1）：

| WDDMVersion（DRIVERCAPS） | DDI version | StartDevice |
|---|---|---|
| 2.6（0x2600） | 0x8001（2.3） | 0xC00000BB |
| 2.3（0x2300） | 0xB004（2.6） | 成功。DXGI に出て、GPU virtualization の初期化も 0。D3D11CreateDevice は 0x887A0020（UMD の CreateDevice が E_NOTIMPL） |

失敗を決めているのは DRIVERCAPS.WDDMVersion で、DDI の版数ではない。DDI 2.3 の表には 2.4 の DDI が入らないので、「WDDMVersion が 2.4 以上なのに、2.4 で必須の DDI が無い」と dxgkrnl が判断していると読める。

#### 9.21.83 v99：DxgkDdiBeginExclusiveAccess / EndExclusiveAccess

Microsoft Learn の「IOMMU-based GPU Isolation」には、WDDM 2.4（Windows 10 1803）から KMD はこの 2 つを実装しなければならない、とある。dxgkrnl は IOMMU の domain を切り替えるとき、scheduler を止めた状態でこの 2 つを前後に呼び、その間 GPU はシステムメモリーを読み書きしてはならない。2.3 で見えていた FlushScheduler の SUSPEND / RESUME の組とも合う。v98 まではどちらも NULL だった。

v99 の変更：

- 2 つを登録する。W-1 では GPU に仕事を出していない（CP を起動していない）ので、止めるものはなく、どちらも何もせずに成功を返す。GPU に仕事を出すようになったら、Begin で GPU が idle になるのを待ち、DMA を止める必要がある。そこは GPU 側のコードで書く。
- trace v9（DDI 62 個）。decw1.py は v9 まで読む。
- DriverVer 20.0.2.99。

試験は profile 1（WDDM 2.6）を ETW つきで 1 回。StartDevice が通り、GPU_PARTITION の QueryInterface まで進むか、ExclusiveAccess が呼ばれるかを見る。通れば profile 2 でも 1 回流す。

v99 の結果（profile 1）：StartDevice は 0xC00000BB のまま。ExclusiveAccess は呼ばれず、失敗の位置（FlushScheduler の RESUME / SUSPEND / RESUME の直後）も変わらない。原因はこれでもない。

#### 9.21.84 v100：DxgkDdiSetVirtualMachineData

COS（compute-only sample、WDDM 2.6、DDI 0xB004）の DDI 表と比べると、COS が登録している WDDM 2.4 の DDI は DxgkDdiSetVirtualMachineData だけで、中身は STATUS_NOT_IMPLEMENTED を返すだけだった（読んだだけで、COS のコードは使っていない）。失敗は「GPU virtualization initialization」の直前なので、dxgkrnl は WDDMVersion が 2.4 以上なら、この関数が表にあることを求めていると考える。

v100 の変更：

- DxgkDdiSetVirtualMachineData を登録する。Epinephrine は GPU の準仮想化をしないので、呼ばれたら記録して STATUS_NOT_SUPPORTED を返す。
- trace v10（DDI 63 個）。decw1.py は v10 まで読む。
- DriverVer 20.0.2.100。

ほかの違いとして、COS は DRIVERCAPS の MemoryManagementCaps.CrossAdapterResource = 1 を立てている。v100 で通らなければ、次に試す。

v100 の結果（profile 1）：StartDevice は 0xC00000BB のまま。SetVirtualMachineData は呼ばれず、失敗の位置も変わらない。電話機の GraphicsDrivers に IOMMUFlags は無い。

#### 9.21.85 v101：DRIVERCAPS をレジストリで切り替える

DDI の登録を 1 つずつ足しても変わらなかったので、DRIVERCAPS の中身を疑う。v101 は、レジストリ値 `EpiCapsX`（Services\Epinephrine、DWORD、既定 0）のビットで次を切り替える。ビルドし直さずに、起動 1 回ごとに試せる。

| bit | 変更 |
|---|---|
| 0 | MemoryManagementCaps.CrossAdapterResource = 1（COS と同じ） |
| 1 | preemption の粒度を COS と同じにする（graphics は primitive、compute は dispatch の境界） |
| 2 | SupportDirectFlip = 0 |
| 3 | MiscCaps.SupportContextlessPresent = 1 |
| 4 | SchedulingCaps.MultiEngineAware = PreemptionAware = 0 |
| 5 | SupportSmoothRotation = 0 |

run_etw.ps1 は `-CapsX <値>` を取り、終わったら値を消す。DriverVer 20.0.2.101。試験は profile 1 で、まず 0x3F（全部）を流す。通れば、ビットを半分ずつ外して原因を絞る。通らなければ、DRIVERCAPS のこの 6 項目は原因ではない。

v101 の結果（profile 1）：

- 0x3F：StartDevice は 0xC000000D（STATUS_INVALID_PARAMETER）で、もっと早い段階（CalibrateGpuClock と QueryChildRelations のあと）で終わった。AzureTriage は「SchedulingCaps.MultiEngineAware is not set by WDDMv2 driver」。bit 4 は WDDM 2 で必須の caps を消すので、試験には使えない。
- 0x2F（bit 4 を除く 5 つ）：0xC00000BB で、v96〜v100 と同じ位置（FlushScheduler の RESUME / SUSPEND / RESUME の直後）。DRIVERCAPS のこの 5 項目は原因ではない。このときは DOD に戻る途中で Code 43（CM_PROB_FAILED_POST_START）と「Driver returned an invalid NTSTATUS 0xC00000BB」も出た。`-Action off` のあとは OK に戻った。

dxgkrnl は、caps が足りないときは「何が足りないか」を AzureTriage に書く（MultiEngineAware の例）。2.4 の失敗にはその記録が無い。dxgkrnl の中で、ドライバーに関係のない処理（IOMMU の domain、GPU の仮想化、ほかの部品の準備など）が失敗している可能性もある。

#### 9.21.86 v102：WDDMVersion 2.3 で先に進む

WDDM 2.4 の失敗の原因は、v96〜v101 で見つからなかった（9.21.81〜9.21.85）。DWM を Adreno で描くという目標には、2.4 以降の機能はすぐには要らない。そこで profile 1 と 2 は、DRIVERCAPS.WDDMVersion を 2.3 にして先に進む。DDI の表は 2.6（0xB004）のままにする。この組み合わせは v98 の試験で StartDevice が通り、adapter が DXGI に出て、UMD も読み込まれた。2.4 の問題は後で調べ直す。そのときは EpiWddmVersion で 2.6 に上書きすれば、同じ失敗を出せる。v97〜v101 で足した 2.4 の DDI と、EpiQai24、EpiCapsX はそのまま残す。

- DriverVer 20.0.2.102。

次は W-1c-2。UMD の CreateDevice を実際に作り、rosumd に沿って Present の流れまでを足す。

v102 の結果：profile 1 と 2 のどちらも、上書きなしで StartDevice が通り（GPU virtualization の初期化も 0）、DXGI に「Epinephrine Display (Akatsuki)」が出た。epiprobe の D3D11CreateDevice は 0x887A0020。umd.log を見ると、runtime は OpenAdapter10_2、GetCaps 130（3DPIPELINESUPPORT）、GetSupportedVersions（2 回）、GetCaps 128（THREADING）、GetCaps 129（SHADER）のあと、CalcPrivateDeviceSize も CreateDevice も呼ばずに CloseAdapter した。KMD 側は OpenAllocation 0xC0000017 ×14 が残る。コミットは cf73186（v98〜v102）。

#### 9.21.87 v103：UMD の DDI 版数を KMD の WDDM 2.3 に合わせる

UMD の GetSupportedVersions は WDDM 2.6、WDDM 1.3、D3D11.1、D3D11.0 を返していた。KMD は 2.3 を返すので、2.6 は使えない。WDDM 2 の KMD に対して runtime が使う WDDM 2.x の UMD DDI は、一覧に 1 つも無かった。rosumd は WDDM 1.3 の KMD と組むので、D3DWDDM1_3 だけを返している。

v103 は UMD の一覧を D3DWDDM2_3、2_2、2_1、2_0、D3DWDDM1_3、D3D11_1、D3D11_0 にする。KMD は変えない。DriverVer 20.0.2.103。

見たいもの：runtime が CalcPrivateDeviceSize と CreateDevice まで進むか。進んだら、そのときの Interface / Version が、runtime の選んだ DDI の版になる。CreateDevice はまだ E_NOTIMPL を返すので、D3D11CreateDevice は失敗のままでよい。

v103 の結果（profile 2）：変わらない。GetSupportedVersions で 7 つとも渡ったが、runtime は GetCaps 128 / 129 のあと CloseAdapter し、CalcPrivateDeviceSize も CreateDevice も呼ばない。D3D11CreateDevice は 0x887A0020。OpenAdapter10_2 で runtime が渡す Interface は 0x000B0011（major 11、minor 17。初期の D3DWDDM2_0 の値）、Version は 0x00060000。版数の一覧が原因ではなさそうなので、次はユーザーモードの D3D11 / DXGI runtime の ETW（Microsoft-Windows-Direct3D11、Microsoft-Windows-DXGI）も一緒に取り、runtime が adapter を捨てる理由を探す（run_etw.ps1 -Um）。

v103 の -Um ETW（v103um）：どのプロセスも UMD の CreateDevice を呼ばない。D3D11 の event には payload が無く、DXGI の JournalEntry には DisplayConfig / VidPnSourceOwner / PRESENT_STATS_DWM2 のエラーしか出ない。runtime が adapter を捨てる理由は ETW からは読めなかった。

v103kmt（epiprobe に KMT QueryAdapterInfo と D3D11CreateDevice の feature level 別の試行を足した）：

- KMT から見た adapter：ADAPTERTYPE 0x10B（Render、Display、ACG）、WDDM_2_0_CAPS 3、GPU MMU caps flags 4 / VA 36 bit、DRIVERVERSION 0x8FC（2.3）、segment 32 MB、WDDM_1_3_CAPS 0x10。おかしな値は無い。
- D3D11CreateDevice は 11_1〜9_1、11_0、10_0、9_1 のどれでも 0x887A0020。DEBUG フラグ付きは 0x887A002D（SDK Layers が無いだけ）。

#### 9.21.88 v104 / v105：UMD caps の切り分け（umd.cfg）

v104 から、UMD は OpenAdapter10_2 で `C:\ProgramData\Epinephrine\umd.cfg`（`[umd]`、値は C 表記）を読む。これで driver package を作り直さずに、caps を切り替えて試せる。

- `Shader`：D3D11DDI_SHADER_CAPS.Caps
- `Threading`：D3D11DDI_THREADING_CAPS.Caps
- `Pipeline`：3DPIPELINESUPPORT の mask
- `Versions`：GetSupportedVersions が返す一覧
  - 0 = WDDM 2.3〜2.0、1.3、11.1、11.0
  - 1 = WDDM 1.3 だけ（rosumd と同じ）
  - 2 = 11.1、11.0
  - 3 = WDDM 2.0 だけ
- `Options`（v105 から）：D3D11_OPTIONS の bit 0 OutputMergerLogicOp、bit 1 AssignDebugBinarySupport

切り分けはスクラッチの bisect_umd.ps1 で行った。W-1 を profile 2 で 1 回 on にし、cfg ごとに epiprobe を走らせ、最後に off に戻す。DriverVer は 20.0.2.104 と 20.0.2.105。KMD は v103 のまま。

結果：

- `Shader` に bit 0x2（D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X）が無いと、runtime は GetCaps 129（SHADER）の直後に CloseAdapter する。
  - 0、0x1（doubles）、0x4（debuggable）では止まる。0x2、0x7 では先へ進む。
  - 10_x の pipeline level を返す UMD に、CS 4.x を求めているように見える。
- bit 0x2 があると、runtime は次の順に GetCaps を聞く。
  - Versions=1 の場合：131 D3D11_OPTIONS、132 ARCHITECTURE_INFO、134 SHADER_MIN_PRECISION、136 D3D11_OPTIONS1 のあと、CalcPrivateDeviceSize と CreateDevice を呼ぶ。
  - Versions=0 の場合：さらに 143 OPTIONS2、152 OPTIONS3、145 MEMORY_ARCHITECTURE（P=0x77 では 151 も）を聞く。
- Versions=1 での CreateDevice の Interface は 0x000B0010（WDDM 1.3）、Version は 0x00010000、Flags は 0x6。
- CreateDevice は E_NOTIMPL を返すので、D3D11CreateDevice は 0x80004001 になる。これは想定どおりで、W-1c-1 の目的（runtime が UMD に何を求めるか）はここで達した。
- Options=0（OutputMergerLogicOp なし）でも、P=0x77（11_1 なし）なら先へ進んだ。

決めたこと：W-1c-2 は rosumd と同じく WDDM 1.3 の UMD DDI で始める。UMD の既定値は Shader=0x7、Options=0x3、Versions=1 にする（rosumd と同じ答え）。v105 の電話上の UMD は Versions の既定値がまだ 0 なので、次の deploy で 1 になる。


#### 9.21.89 v106：W-1c-2 段 A、記録だけの stub device

`tools/gen_umd_stubs.py` は、EWDK の header から D3DWDDM1_3DDI_DEVICEFUNCS（164 個。D3D10PSGP の 2 個は除く）と DXGI1_3_DDI_BASE_FUNCTIONS（18 個）の並びを読む。そこから、名前付きの stub 表 `src/epinephrine/umd/epiumd_stubs.inc` を作る。

stub の動き：

- 引数を見ずに 0 を返す。CalcPrivate* の slot は 256 を返す。ARM64 では引数がレジスタで渡るので、引数を見ない関数を呼んでも壊れない。
- slot ごとに、呼ばれた最初の 2 回だけを umd.log に書く。DestroyDevice で、呼ばれた回数を slot ごとにまとめて書く。
- 表の大きさは static_assert で header と照合する。

stub ではなく中身を実装した DDI（出力を書く必要があるもの）：

- CheckFormatSupport、CheckMultisampleQualityLevels、CheckCounterInfo：rosumd と同じ答え。
- CheckDirectFlipSupport：FALSE を返す。
- DestroyDevice：記録する。

CreateDevice は Interface が WDDM 1.3 のときだけ、この表を入れて S_OK を返す。DriverVer 20.0.2.106。

v106 の結果（profile 2）：

- epiprobe の D3D11CreateDevice は、どの指定でも成功した。返った feature level は 11_1、11_0、10_0、9_1。
- TextInputHost、dxdiag、epiprobe が device を作った。
- device を作るときに runtime が呼ぶもの：
  - CheckCounterInfo
  - GetCaps 137（MARKER）
  - 既定の state（blend、depth-stencil、rasterizer、sampler）を Create して Set する
  - 6 つの stage に Set*Samplers を 2 回ずつ
  - SetRenderTargets
  - CheckFormatSupport 93 回、CheckMultisampleQualityLevels 2730 回
- TextInputHost はさらに CreateResource、SRV / RTV、VS / PS、DynamicIABufferMapNoOverwrite まで進んだ。
- DXGI の DDI はどれも呼ばれていない。dwm.exe は UMD を読まない。表示は Basic Display のままで、VidPN が出来ていない（9.21.78 以降）。
- KMD は v103 から変えていない。DOD への戻りも OK。

次：

- CreateResource を pfnAllocateCb で実体化する。
- Map / Unmap を pfnLockCb で実体化する。
- DXGI の Present を pfnPresentCb で実体化する。
- DWM がこの adapter を使わない件（VidPN）を KMD 側で詰める。
- WDDM 2.x の KMD と GpuMmu で実際に描画する前に、UMD DDI を D3DWDDM2_0 以上に上げる。1.3 DDI の pfnRenderCb（allocation list / patch list）は、GpuMmu の KMD では使えない。上げると GetCaps 143 / 152 / 145 と、WDDM 2.0 の device 関数が必要になる。


#### 9.21.90 v107 / v108：OpenAllocation を private data から作る。v108 の on で黒画面と pnputil の停止

v107（trace v11）：OpenAllocation で失敗したときの値を WddmTrace に足した。

- OpenAllocNull、OpenAllocBadMagic（回数）
- 最後の呼び出しの hdata 下位 32 bit、magic、NumAllocations、Flags、PrivateDriverDataSize、alloc ごとの PrivateDriverDataSize

v107 で分かったこと：

- Flags.Create = 1 の OpenAllocation で、DxgkCbGetHandleData が NULL を返す。v106 までの KMD は、ここで EPI_ALLOCATION が取れる前提だった。
- alloc の private data は 0x28 B で、EPI_ALLOC_DESC（40 B）と同じ大きさ。OpenAllocation の oi->pPrivateDriverData に入っている。

v108 の変更：

- EPI_DEVICE_ALLOCATION に EPI_ALLOC_DESC の写しを持たせる。Alloc は NULL でもよい。
- desc は、GetHandleData で取れたときはそこから、取れないときは oi->pPrivateDriverData から作る。private data は、大きさが sizeof(EPI_ALLOC_DESC) で Magic が EPI_ALLOC_MAGIC のときだけ使う。
- 作れないとき、private data があれば STATUS_INVALID_PARAMETER、なければ STATUS_NO_MEMORY を返す。
- DriverVer 20.0.2.108。

v108 の結果（profile 2、run_w1 on）：

- pnputil の restart が戻らず、電話の画面が黒いままになった。off も、pnputil の段で止まった。
- EpiWddmMode は 0 に戻してあったので、WinRM から shutdown /r /f /t 0 を送って再起動した。
- 原因はまだ分からない。dxgkrnl が v107 より先まで進み、device を止めるときに GPU idle / flip / fence を待って戻らない、と見ている。電話が起きたら EpiDiag の WddmTrace を読む。

再発に備えて、scratchpad の run_w1.ps1 に次を足した：

- -Watchdog（既定 240 秒）。restart の前に、SYSTEM の予定タスク EpiWatchdog を登録する。その時刻になると shutdown /r /f /t 0 が走る。run が終わったら登録を消す。
- pnputil を Start-Process で起こし、60 秒待っても終わらなければ watchdog を消して shutdown /r /f /t 5 を送り、abort を返す。

WDDM 2.0 virtual mode について調べたこと（MS Learn「GPU virtual memory in WDDM 2.0」「Residency overview」）：

- GpuMmu の KMD では、UMD は allocation list / patch list を使わず、SubmitCommandCb で出す。
- residency は device ごとの residency list で明示する（pfnMakeResidentCb / pfnEvictCb、paging fence）。resident でない allocation を GPU が触ると device removed になる。
- DXGK_CONTEXTINFO_NO_PATCHING_REQUIRED の context には、primary への書き込み用に 16 entry の allocation list が付く。Present の引数は、今も allocation list で渡す。
- 結論：1.3 DDI の pfnRenderCb は、この virtual node では使えない。UMD を D3DWDDM2_0 DDI に移す。必要なもの：
  - p->pWDDM2_0DeviceFuncs と DXGIBaseDDI.pDXGIDDIBaseFunctions5（DXGI 1.4）
  - pWDDM2_0UMCallbacks->pfnCreateContextVirtualCb で context を作る
  - pfnAllocateCb の D3DDDI_ALLOCATIONINFO2（Primary、VidPnSourceId）。private data に EPI_ALLOC_DESC を入れる。KMD の制限は SizeBytes が 32 MB 以下、shared / primary では CpuVisible = 0。
  - Map は pfnLock2Cb / pfnUnlock2Cb、Present は DXGI の pfnPresentCb に hContext を付ける。

#### 9.21.91 v109：W-1c-2 段 B、WDDM 2.0 DDI の CPU device（机上のみ、未実機）

9.21.90 の結論どおり、UMD に D3DWDDM2_0 の device を足した。umd.cfg の Versions=3 で使う。既定は Versions=1 のままなので、何もしなければ v106 の stub device と同じ動きになる。

generator（tools/gen_umd_stubs.py）：

- 表を 4 つにした：WDDM 1.3（164）、DXGI 1.3（18）、WDDM 2.0（168）、DXGI 1.4（21）。
- D3DWDDM2_0DDI_DEVICEFUNCS は、d3d10umddi.h の中で D3D11DDI_MINOR_HEADER_VERSION ごとに 3 回定義されている（< 6、< 9、それ以外）。今のヘッダーで有効な最後の定義を使う。最初の定義（175 slot）を使うと static_assert で止まる。

UMD の WDDM 2.0 device（src/epinephrine/umd/epiumd_dev20.inc）：

- GPU はまだ使わない。resource の中身はすべて CPU から見えるメモリに置き、Clear / Copy / CopyRegion / UpdateSubresourceUP / Map を CPU で行う。
- 表示または共有に使う resource（BIND_PRESENT、pPrimaryDesc、MISC_SHARED）は KMD の allocation にする：
  - pfnAllocateCb に D3DDDI_ALLOCATIONINFO2 を渡す。中身は EPI_ALLOC_DESC で、Primary と VidPnSourceId も付ける。
  - resource の private data は EPI_UMD_SHARED_DESC で、OpenResource のときに読む。
  - MakeResident してから、paging fence を CPU で待つ。
  - Lock2 で map し、resource が生きている間は map したままにする。
- それ以外の resource は HeapAlloc に置く。
- CreateDevice で pfnCreateContextVirtualCb（node 0、3D）と pfnCreatePagingQueueCb を呼ぶ。DestroyDevice で壊す。
- DXGI：
  - Present / Present1 は、pfnPresentCb に hSrcAllocation / hDstAllocation / hContext / pDXGIContext を渡す。
  - RotateResourceIdentities は、中身（メモリ、hAlloc、hKMResource）を rosumd と同じ向きに回す。
- Draw と shader は、記録だけの stub のまま（W-6）。
- 1.3 の device（Versions=1）は v106 のまま。

KMD（v109）：

- EPI_ALLOC_CPUVIS（0x10）を足した。UMD がこれを立てると、shared / primary の allocation も CpuVisible になる。flip するので Cached にはしない。
- vidmem segment はもともと CpuVisible なので、Lock2 で CPU から書ける。flip されると、KMD の scanout がその vidmem を UEFI framebuffer に写す（9.21.78）。

epiprobe：

- D3D11CreateDevice の最初の成功の後に、次の確認を足した：
  - default の texture と shared の texture（64×32 BGRA）を Clear して、staging に Copy し、Map して画素を読む。
  - 最後の画素を UpdateSubresource で書き換えて、もう一度読む。
  - dynamic buffer を WRITE_DISCARD で Map して書き、staging に Copy して読む。
- 結果は "D3D11 res <名前> ok|FAIL" の形で出る（run_etw の probe filter に入る）。

v109 は build、sign、desk test まで通した。DriverVer は 20.0.2.109。実機ではまだ動かしていない。v108 で pnputil が止まった原因を先に読む（run_w1 -Action check で WddmTrace を見る）。

試験の手順（電話が Windows で起きてから）：

1. run_w1 -Action check で、v108 が止まったときの trace を読む。
2. v109 を deploy する。
3. 1 回目は Versions=1 のまま run_w1 on と epiprobe を回し、v108 の停止が直ったかを見る（-Watchdog 240 付き）。
4. 2 回目は bisect_umd で Versions=3 にして、epiprobe の "D3D11 res" の行と umd.log の AllocateCb / Lock2 / CreateContextVirtual を見る。

#### 9.21.92 v109〜v112：DWM が Epinephrine の primary で動く。ETW AzureTriage で dxgkrnl の決まりを読む

ETW（DxgKrnl、Direct3D11、DXGI、run_etw -Um）の AzureTriage（event 494）は、dxgkrnl が断った理由を文で出す。v109 以降は、これを読んで直した。

v109：mode set が CommitVidPn の前で止まり、表示まわりがすべて固まった。

- 理由："Driver did not create CPUVisible allocation for standard allocation type 2"（0xC000000D）。shadow surface は CPU から見えないといけない。
- v110 で shadow surface に EPI_ALLOC_CPUVIS を付けた。

v110（Versions=1）：

- CommitVidPn、flip、scanout、VSync が動き、DWM が Epinephrine を primary にして起動した。
- DWM は 0xC00001AD（STATUS_FATAL_MEMORY_EXHAUSTION）で落ちた。1.3 の stub device は Map を持たないため。

v110b（Versions=3）：

- DWM は WDDM 2.0 の CPU device を 8 回作ったあと、0x8898008D で落ちた。
- 理由：GetStandardAllocationDriverData が STATUS_NOT_SUPPORTED を返した（"Driver returned an invalid NTSTATUS code"）。GDI の加速がなくても、GDI surface は求められる。

v111 / v112：

- UMD：GetCaps の D3DWDDM2_0DDICAPS_GPUVA_CAPS で、MaxGPUVirtualAddressBitsPerResource = 36 を返す。
- KMD：GDI surface（TEXTURE / STAGING と、その CPUVISIBLE 版）を CPU 可視の allocation として作り、Pitch を返す。ほかの型には STATUS_INVALID_PARAMETER を返す（STATUS_NOT_SUPPORTED は使わない）。

v112 の結果：

- KMD の Fail は 0 になった。
- DWM は buffer を 15 個作り、1080x2400 の BGRA（RT / SR / PRESENT）まで進んだ。
- 残った理由は次の 2 つ：
  - DWM の Lock2 が E_INVALIDARG："Cached CPUVisible allocations must have an aperture segment in their supported segment set to be locked."（14 回）
  - Explorer と TextInputHost の shared allocation（flags 0x18）の AllocateCb が E_INVALIDARG："Shareable can only be used in combination with CpuVisible if the supported segment set contains exclusively aperture segment"（7116 回）
- D3D11 は "Removing device."（0x887A0005）を出して device を作り直し続けた。

Present の DMA：DmaBufferLength が 0 だと dxgkrnl が assert するので、Present は 8 byte を書いて pDmaBuffer を進める（v113 に入れた）。

#### 9.21.93 v113〜v116：aperture segment、SetDisplayMode。DWM の flip が KMD に届く

v113（KMD）：

- CPU 可視の allocation は、すべて uncached にした（Cached = 0）。
- shared で CPU 可視の allocation は、aperture segment（segment 1）だけに置く。
- aperture segment を 4 MB から 256 MB（65536 page）にした。
- paging の FILL / TRANSFER と CPU scanout は、aperture 側も扱う。aperture の PFN 表（MAP_APERTURE_SEGMENT）から MDL を作ってマップする（EpiMapAperture）。

v113 の結果：

- DWM の 1080x2400 の allocation 6 個が、作成も Lock2 も成功した。Present 16 回はすべて S_OK。
- Explorer の shared allocation のエラーは 0 になった。PagingError も 0 になった。
- 残った問題：CDD の CreateDeviceBitmap（shadow surface）が、同じ "Shareable ... exclusively aperture" で 12 回断られた。その後、DWM の flip が STATUS_GRAPHICS_PRESENT_DENIED（0xC01E0005）になり、SetDisplayMode が DEVICE_REMOVED になった。

v114：shadow surface も aperture に置く（v113 では shadow だけ video memory に残していた）。

- 1 回目は StartDevice が 0xC000009A で失敗した。driver の入れ替えを繰り返して物理メモリが細かくなり、32 MB の連続した VidMem が取れなかったため。再起動で直る。
- 2 回目は WDDM に切り替わった 17 秒後に黒画面で固まった。電源ボタンで再起動した。WddmTrace はワーカーが書くので、固まったときの値は残らなかった。

v115（trace version 12）：

- watch thread が 1 秒ごとに WddmTrace を書いて ZwFlushKey する。強制再起動の後でも値が残る。
- 新しいカウンタ：WorkerPhase（0 待ち、1 RunQueue、2 Scanout、3 WriteTrace）、WorkerLoops、ApMapOk / ApMapFail、ApFill / ApXfer、ApScan / ApScanFail、WatchWrites。decw1.py は V12 を読む。
- 結果：固まらなかった（v114 の固まりは毎回は起きない）。ApMap と PagingMap は 0 のまま。GpuMmu では、aperture の allocation も GPU VA（VIRTUAL_FILL / VIRTUAL_TRANSFER）で扱われる。
- "Shareable" のエラーは消えた。
- DWM は Present 16 回を S_OK で返したが、KMD の SetVidPnSourceAddress は 1 回（CDD）だけで、DxgkDdiPresent は呼ばれなかった。
- DXGI の "Failed to get D3DKMT_PROPERTIES_TYPE_PRESENT_STATS_DWM2"（0xC00002B6）のあとに D3D11 の "Removing device." が出た。VidSchMarkDeviceAsError（VidSchErrorDriverFaulted）は、D3D11 が device を外した結果。

v116（UMD）：DXGI の pfnSetDisplayMode が記録だけの stub だった。今は pfnSetDisplayModeCb に primary の hAllocation を渡す。

v116 の結果：

- SetDisplayMode は S_OK になった。DWM の flip が KMD に届く：Flips 9、ScanCopies 9、PresentFlip 4。
- 残った問題 1：DWM の flip の Present が E_FAIL（0x80004005）になり、DWM はスワップチェーンを作り直し続ける。先に PRESENT_STATS_DWM2 の取得が DEVICE_REMOVED になる。VSync は DXGK_INTERRUPT_CRTC_VSYNC で、PhysicalAddress は最後に scanout した primary（LastFlipAddr 0x1DAC000）。原因はまだ分からない。
- 残った問題 2：VaWalkFail 11、PagingError 26。VIRTUAL_FILL の VA 0x120000 で、page table を level 0 から辿れない。

CLOCK_WATCHDOG_TIMEOUT（0x101）が 2 回出た。どちらも電話の再起動の途中で、WDDM の動作中ではなかった（持病）。

#### 9.21.94 v117〜v122：DMA のない Present、Present1 の surface、VSync 割り込みの停止、0xD1 の原因（MPO の DDI）、時計の矩形のノイズ

v117（KMD）：

- GpuMmu の virtual context に来る Present は、DmaSize 0 で DMA buffer もない。v116 ではそこで STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER を返し、DWM の flip の Present が E_FAIL になっていた。
- いまは DMA buffer がなければ何も書かずに STATUS_SUCCESS を返す。trace version 13 で PresentNoDma と PresentLastDmaSize を数える。
- 結果：DWM のスワップチェーンは 1 つで安定し、Present 12 回すべて S_OK、Flips 14、ScanCopies 14。
- v116 で見えた PRESENT_STATS_DWM2 の DEVICE_REMOVED は、DOD から WDDM への adapter の入れ替え（DdiRemoveDevice と DdiStartDevice の間）で出るだけで、問題ではなかった。

v118 / v120（UMD）：

- LogonUI の Present1 は SurfacesToPresent 2 で来る。v117 では surface ごとに PresentCb を呼んでいたため、2 回目を kernel が 0xC0000001 で断り、D3D11 は "Removing device due to driver error"（0x887A0020）で device を作り直し続けた。
- DXGIDDICB_PRESENT が取る source allocation は 1 つなので、v120 では最初の surface だけを present する。v121 の実機で、"Removing device" が 0 回になったことを確かめた。

v119 / v120（KMD、MDSS INTF の VSync 割り込み）：

- EpiVsyncStart は、boot 時の INTR_EN を BootIntrEn に保存し、frame の割り込みを止めてから INTR_CLEAR を書く。
- ISR は、HwArmed が 0 のときに来た frame の割り込みを StrayFrames として数え、止める。
- adapter が D0 を離れるとき、EpiVsyncPowerDown で割り込みを止める。
- この変更では、電話の再起動のときの DRIVER_IRQL_NOT_LESS_OR_EQUAL（0xD1）は止まらなかった。

0xD1 の原因（minidump の解析。kd は使っていない）：

- bugcheck の引数は 0、0xB、8、0。IRQL 0xB で、アドレス 0 を実行した。
- 呼び出しの流れ：dxgmms2+0x8DF0 → KeSynchronizeExecution → dxgmms2+0x39070 → dxgkrnl+0x4D9D8 の DDI 呼び出し → NULL。
- dxgkrnl+0x4D9D8 は `[adapter+0x360]` の DDI を、MiniportDeviceContext（`[adapter+0x118]`）と引数で呼ぶ。この関数は WdLog に DDI の番号 0x1400 を渡す。
- dxgkrnl の中にある、DDI の番号から名前への switch（0x1C02EA838、番号 0x1389〜0x1429、名前は 0x1E6000 付近の UTF-16 文字列）で、0x1400 は DdiSetVidPnSourceAddressWithMultiPlaneOverlay だった。
- 同じ表で調べた DIRQL の呼び出しは、次のとおり：
  - SubmitCommand 0x208、PreemptCommand 0x210、QueryCurrentFence 0x258、SetVidPnSourceAddress 0x278
  - ResetEngine 0x330、SetVidPnSourceAddressWithMultiPlaneOverlay 0x360、…Overlay2 0x3E0
  - CancelQueuedFlips 0x588、SetInterruptTargetPresentId 0x590、UpdateFlipQueueLog 0x580
- adapter の中の DDI 表の並びは DRIVER_INITIALIZATION_DATA の並びと一致しない。そのため、ずらし幅で名前を当てる方法は使えない。
- v121：DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay と …Overlay2 を登録した。有効な plane のうち LayerIndex が最も小さいものを、SetVidPnSourceAddress と同じ flip の処理（EpiWddmFlipTo）に渡す。trace version 14 で FlipMpo、FlipMpo2、FlipMpoNoPlane、FlipMpoLastPlanes を数える。
- v121 と v122 の実機では、どちらも 0xD1 は出ず、再起動も通った。ただし MPO の DDI はどちらも呼ばれていない（FlipMpo 0）。この 2 回では、0xD1 の再現条件そのものを確かめられていない。

時計の矩形のノイズ（v121）：

- ロック画面で、時計の位置だけにノイズが出て、ほかは黒かった。
- v122 の UMD は、Copy、CopyRegion、UpdateSubresourceUP、ClearRtv を、resource の番号（C は作ったもの、O は開いたもの）付きで記録する。
- DWM の Present1 は dirty rect 2 つ、(345,407)〜(735,623) と (944,2337)〜(974,2359) で来た。DXGI のランタイムは、その外側を前のバッファ（C19）から新しいバッファ（C20）に CopyRegion 7 回で写した。
- dirty rect の中は、DWM が Draw で描く場所である。CPU device は Draw を実行しないので、そこには video memory に前から残っていた中身が見えていた。
- v122 は、KMD の allocation を Lock2 した直後に 0 で埋める。描かれていない場所は黒になる。
- 表示の経路（DWM → flip → scanout → パネル）は最後までつながった。残りは描画（Draw）である。

次（ユーザーの決定、2026-11-15）：Draw は CPU で実装しない。目標 B の本来の道（W-2 以降、Turnip で GPU に描かせる）に進む。

#### 9.21.95 W-2 の仕様：WDDM の GpuMmu の page table を、Adreno の SMMU が読める形にする

目的：

- VidMm が作る GPU の仮想アドレス空間（GpuMmu）を、GPU（SMMU の context bank）がそのまま辿れるようにする。
- W-3（CP による投入）と W-6（Turnip による描画）は、この上で動く。

いまの形（v122）：

- GpuMmu は emulated である。PageTableUpdateMode は DXGK_PAGETABLEUPDATE_CPU_VIRTUAL。
- 3 段、各段 256 entry（index 8 bit）、VA 36 bit。
- page table は segment 0（system memory）にあり、entry は DXGK_PTE（16 byte）をそのまま書いている。
- CPU の worker（EpiVaMap）がこれを辿って、paging の FILL / TRANSFER を CPU で行う。

W-2 は 2 つに分ける。

**W-2a（私、DXGK 側のみ。GX は使わない。電話の試験は W-1 と同じ）：** page table の中身を ARMv8 の stage 1（VMSAv8-64、4 KB granule）の descriptor にする。

段の形：

- VA は 36 bit のまま（T0SZ = 28）。
- 段 0（root）は L1：index 6 bit、64 entry、512 byte。段 1 は L2、段 2 は L3 で、どちらも index 9 bit、512 entry、4096 byte。
- DXGK_PAGE_TABLE_LEVEL_DESC は段ごとに PageTableIndexBitCount と PageTableSizeInBytes を返す（6 / 512、9 / 4096、9 / 4096）。alignment は大きさと同じ。GetRootPageTableSize は 64 を返す。

entry の形（UPDATE_PAGE_TABLE で DXGK_PTE から変換し、8 byte で書く）：

- 物理アドレスは、DXGK_PTE の Segment と PageAddress から作る：
  - segment 0：PageAddress がそのまま PFN。
  - aperture：W->Aperture[] の PFN。
  - video memory：W->VidMemPa + offset。
- Valid = 0 は invalid descriptor（0）にする。Zero = 1 は、読み出し専用の 0 の page（driver が 1 page 持つ）にする。
- L1 / L2 の Valid：table descriptor（bit[1:0] = 0b11、next-level table address）。
- L3 の Valid：page descriptor。
  - bit[1:0] = 0b11、AF = 1、SH = outer shareable（0b10）。
  - AttrIndx は、SMMU が MAIR で Normal non-cacheable に割り当てた番号（W-2b で決める）。
  - AP[2] = ReadOnly。AP[1] = 1（unprivileged 可）。
  - UXN / PXN = NoExecute。nG = 0。
- LargePage（64 KB）は使わない（LeafPageTableSizeFor64KPagesInBytes 0 のまま）。

CPU の worker：

- EpiVaMap は descriptor を辿る。物理アドレスが VidMem の範囲にあれば W->VidMem から、そうでなければ PFN を map して読む。
- これで、descriptor の形がまちがっていれば、W-2a の時点で paging の FILL / TRANSFER の失敗（VaWalkFail）として出る。GPU なしで形を確かめられる。

キャッシュ（W-2b の前に決める）：

- 現在、VidMem は MmCached の連続メモリで、page table は VidMm が渡す CpuVirtual（cached）に書いている。SMMU の table walk と GPU は、CPU のキャッシュとコヒーレントでない前提で考える。
- 案 1：VidMem を MmWriteCombined（Normal NC）で取る。page table の書き込みの後は、descriptor を書いた範囲を clean する。
- 案 2：page table を PageTableSegmentId で VidMem segment に置き、WC の mapping から書く。
- どちらにするかは W-2a の実装で決める。案 2 のほうが、SMMU 側から見たときに単純である。

試験（W-2a）：

- run_etw -Um を v122 と同じ手順で行う。
- 合格の条件：PtBad 0、VaWalkFail 0、PagingError が v122（3）より増えない、DWM の Present と flip が v122 と同じ。
- 追加の trace：段ごとの PTE の数、Zero の数、PA の種類（sysmem / aperture / vidmem）ごとの数。

**W-2b（ユーザー、SMMU と CP。GX あり。再起動の後に行う）：** GPU が WDDM の page table を辿る。

- SMMU CB0 の TCR / MAIR を W-2a の形に合わせる：T0SZ 28、4 KB granule、walk は non-cacheable。AttrIndx の番号を W-2a に伝える。
- TTBR0 を、WDDM の root（SetRootPageTable で KMD が受け取る物理アドレス）に向ける。
- process が変わるときの TTBR0 の切り替え方法を決める：
  - CP_SMMU_TABLE_UPDATE を ring に置く（Turnip / msm と同じ）か、
  - SMMU の register を CPU から書くか。
  - TLB の無効化も、どちらの方法でもあわせて必要になる。
- 確かめ方の案：
  - P-2 の仕組みの IB で、WDDM の allocation の GPU VA に CP_MEM_WRITE で値を書く。
  - KMD はその allocation を CPU から読んで、値を照合する。
  - その際、SMMU の fault（FSR / FAR）が 0 であることも確かめる。
- KMD が渡す API（私が書く）：
  - 現在の root の物理アドレスと世代番号を返す。
  - FLUSH_TLB の paging operation の回数と、最後の root を返す。

決めてもらうこと（ユーザー）：

1. VA 36 bit / 3 段の形でよいか（SMMU の T0SZ と合わせる）。
2. TTBR0 の切り替えを CP の packet で行うか、CPU で行うか。
3. W-2a の実装を先に進めてよいか（GPU を使わない変更）。

W-2a の実装と結果（v123、trace version 15）：

- 決定（ユーザーは「最善の方法で」）：
  - VA は 36 bit・3 段のままにする。
  - TTBR0 の切り替えは CP の packet（CP_SMMU_TABLE_UPDATE）で行う。
  - キャッシュの扱いは W-2b で決める。
- descriptor のビットは epi_smmu.cxx の page と同じにした：
  - page：AttrIndx 0（MAIR 0x44 の Normal NC）、NS、AP[1] = 1、outer shareable、AF、nG。ReadOnly は AP[2]、NoExecute は PXN と UXN。
  - table：NSTable。
- Zero の PTE は、EPI_WDDM の中の 0 の page（page aligned）を読み出し専用で指す。
- 結果：
  - PtBad 0、PtPaBad 0、WalkBadDesc 0。
  - descriptor は table 28、page 30402、invalid 1234 個を書いた。page の向き先は sysmem 7642、vidmem 22788。
  - VIRTUAL_FILL 12 回（60768 KB）と VIRTUAL_TRANSFER 4 回（20256 KB）は、CPU がこの descriptor を辿って行った。DWM の Present / flip は v122 と同じに動いた（PresentFlip 8、Flips 11）。
- 残り：
  - VaWalkFail 1（VA 0xA10000、leaf が空）と PagingError 2。v116 以降、毎回少数出ているもので、W-2a で増えてはいない。
  - ScanMaxUs が 237669 だった（v122 は 8316）。1 回だけの遅れか、まだ分からない。

W-2b の実装（v124 / 起動経路の修正 v125、trace version 16。実機は未試験）：

- v124 には起動経路の欠落があった。probe は DOD モードでしか呼ばれず、`run_w1` / `run_etw` による切り替えで GPU session が停止するため、記載していた「再起動 → flags → run_etw -Um」では WDDM の要求を受け取れない。D-1 も過去の起動の registry metadata を使っていた。以下は v125 の経路・手順に修正したもの。
- 有効化は WDDM の起動前に一度に設定する。Services\Epinephrine の `EpiWddmMode=2`（この driver load だけ WDDM）、`EpiWddmProfile=2`、Device Parameters の `EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2=0x1FFF`（P-2 の全前提 + bit12 W-2b）。設定後に再起動するか、この設定を持つ driver を一度だけ load する。DOD で先に GPU session を起動してから WDDM に切り替える手順は使わない。従来の `Probe2=0xFFF` 以下では WDDM 用の GPU session を起動しない。DSDT v34 以降・Adreno SMMU の排他的所有・firmware / zap は従来と同じ前提。
- v125 の StartDevice は、まず `DxgkCbAcquirePostDisplayOwnership` で今回の POST framebuffer を取得する。その 6 DWORD を `EpiGpuWddmProbe` に渡し、session の構造体にコピーする。WDDM 経路では registry の DispSnapshotStatus や昔の DispPhysLow に依存せず、この新しい値を D-1 の条件と照合する。実際の PA / geometry が合わない場合は条件を緩めず、GPU に触る前に失敗させる（GpuProbeStatus=10）。
- WDDM 用の probe は mode 1/2、profile 2、上記の flags が完全に一致するときだけ許可する。P-2 self-test の画面復元、P-2 mailbox と W-2b mailbox の open が終わってから StartDevice に handover し、その後に VSync / WDDM worker を起動する。self-test 不一致・mailbox 不成立・session 作成失敗では、試験を要求した StartDevice 自体を失敗させる。停止時は GPU session を先に止め、borrow 中の要求を detach 後に完了 / cancel してから WDDM worker と root/data を解放する。WDDM worker の初期化失敗時にも GPU session を止める。
- 旧構成は GMU stream 5 と GPU stream 0/1 が同じ CB0 を使う。そのまま TTBR0 を変えると GMU firmware と CP 自身の mapping が消えるため、W-2b の opt-in 時だけ、起動前に GMU stream 5 を CB1 に分ける。GPU は指定どおり CB0 のまま。両 bank の変更箇所を保存し、停止時に両方の TLB sync / 復元を行う。
- CB0 の TCR は `0xA020201C`。TTBR0 は VA 36 bit（T0SZ=28）、TTBR1 は上位 4 GB（T1SZ=32）。どちらも 4 KB granule / outer shareable / NC walk。TG1 の 4 KB は `0b10`（TG0 の `0b00` と異なる）。MAIR0 は `0x44`、W-2a の AttrIndx=0 のまま。CB1 は従来の `0x802020` / boot root を使う。
- TTBR1 に boot page table を保持し、`0xFFFFFFFF70000000`（SQE）、`0xFFFFFFFF70010000`（ring）、`0xFFFFFFFF70020000`（RPTR shadow）で参照できるようにする。v128 は CP を起動する前の G-1 からこの alias を使い、動作中に base を変えない（v127 までは idle 時に切り替えており、下記の実機 timeout を受けて修正）。WDDM が所有する page table への private mapping の追加はしない。
- P-1/P-2 の GPU owner thread が、paging worker からの要求を処理する。ring に `CP_SMMU_TABLE_UPDATE`（opcode `0x53`、4 payload DWORD、CB0、ASID2）を置き、UCHE invalidate、IB の `CP_MEM_WRITE`、完了 event、boot TTBR0（ASID1）への復帰と invalidate / 完了 event を順に実行する。切り替え packet は TLB invalidate / sync も行う。同じ root の FLUSH_TLB でも packet を省かない。復帰後は TTBR0 / TTBR1 / TCR / MAIR の readback と idle を確かめる。v128 では CP base は高位 alias のまま保持する。
- allocation の試験は `VIRTUAL_FILL` の後、その submission の root と書き込み可能な leaf を使う。先頭 DWORD の元の値を保存し、異なる値を GPU に書かせ、CPU が照合して元の値に戻す。read-only / Zero leaf は対象外。成功済みの root 世代では同じ試験を繰り返さない。`FLUSH_TLB` は DMA record に残し、paging の順番で root の切り替え / 復帰だけを実行する。
- キャッシュは既存の cached mapping を維持し、明示的に受け渡す。descriptor 更新後に table 全体を `KeFlushIoBuffers` で clean し、Zero page も初期化後に clean する。検証先の data page は GPU に渡す前に clean、完了後に CPU 用に invalidate し、元の値を戻した後にも clean する。cached な VidMm page に NC の alias は作らない。この受け渡しは W-2b の検証用であり、将来の W-3/W-6 の全 allocation の同期は別途必要。
- KMD API は `epi_wddm.hxx` の `EpiWddmQueryRoot`。QueueLock の下で、最後の SetRootPageTable の物理アドレス、世代番号、FLUSH_TLB の DDI 呼び出し回数と最後の root を返す。submission は context の root と世代を queue 時に保存する。API の snapshot 自体は page の lifetime を延長しないため、GPU owner への実際の受け渡しには、resident な root/data を保持している paging worker の要求を使う。
- 要求中は paging worker が GPU の完了を待ち、paging fence を先に返さない。100 ms 以内に GPU が完了しなければ session を失敗させ、通常の reset / SMMU detach に進む。失敗した要求を解放するのは detach 後。teardown 自体が失敗して KeepCx になった場合は、WDDM root/data も保持して待ち続ける（この場合 StopDevice も完了しない）。参照中の page table を timeout だけで解放しないための制約。
- trace：
  - `GpuWddmMmu` は GPU 側の最後の `EPI_W2B_JOB`（64 byte）。Checks は 1=preflight、2=boot root / idle へ復帰、4=CB0/CB1 の fault ビットがなく FAR/FSYNR が前後で不変、global fault も発生していないこと（v127 で修正）。FSR の生の値は FORMAT を含むため、0 とは限らない。
  - `WddmTrace` version 16 に `W2Attempts`、`W2Good`、`W2CacheCleans`、`W2Last`、`W2WritesGood`、`W2LastWrite`、`W2Disabled` を追加。CPU の値が一致した write は Checks bit3 も立つ（`W2LastWrite.Checks=0xF`）。TLB-only は Checks=7。後続の FLUSH_TLB が来ても `W2LastWrite` は残る。最初の失敗で W2Disabled=1 にして、この adapter での追加の検証要求を止める。
- ホスト検証：`tools\smmu_test\build.cmd H`。実コードを使い、CB1 の保存 / 復元 / 失敗時の保持、CB1 TLB timeout、TG0/TG1、TTBR1、root の 512 byte alignment、36 bit VA、packet の parity と切り替え順序、ring の末尾をまたぐ投入、GPU timeout を確認。v125 では、fresh な display が stale registry より優先されること、fresh 側の不一致を古い値で隠さないこと、WDDM mode/profile/flags の制限、両 mailbox が開いてから handover すること、P-2 self-test 不一致 / FB region 不在では handover しないことも確認した。従来の SMMU / GMU / P-1 / P-2 テストも合格。ARM64 Release build と stack check も合格（v125 の最大 frame は EpiGpuProbeRun の 1904 byte）。build script の hash 出力は bare PowerShell でも動くように .NET SHA256 にした。
- 実機の合格条件：上記の設定を WDDM の driver load 前に入れ、起動後は driver の交換・disable/enable・モード変更を行わず ETW と probe / trace だけを取得する。従来の `run_etw -Um` が driver の交換や restart を行う場合はそのまま使わない。`GpuD1DisplaySource=1`、`GpuD1Precondition=0`、`GpuWddmRequested=1`、`GpuWddmStartStatus=0`、`GpuWddmReady=1`、`GpuSessionState=1` をまず確認する（Ready は起動時の handover 成功であり、現在の生存は SessionState / heartbeat も見る）。その後 `W2WritesGood>0`、`W2Attempts=W2Good`、`W2Disabled=0`、`W2LastWrite.Status=0`、Checks=0xF、fault ビットがなく FAR/FSYNR が前後で不変であること、後続の heartbeat / Present が継続し、停止時に SMMU の両 bank が復元され KeepCx=0 になること。PtBad / PtPaBad / WalkBadDesc が増えないことも確認する。各版の PC ビルドは未署名で、ホスト検証だけでは実機成功とはしない。
- ハードウェアの事実に使用した資料（コードは取り込んでいない）：[Linux a6xx_gpu.c の table switch](https://raw.githubusercontent.com/torvalds/linux/v6.12/drivers/gpu/drm/msm/adreno/a6xx_gpu.c)、[freedreno PM4 の packet format](https://chromium.googlesource.com/chromiumos/third_party/mesa/+/refs/heads/stabilize-13982.70.B-chromeos-amd/src/freedreno/registers/adreno/adreno_pm4.xml)、[CP_SMMU_TABLE_UPDATE の TLB invalidate に関する説明](https://lkml.iu.edu/2208.2/07571.html)。

v126：停止位置の保持と、0x1A30 から handover までの breadcrumb（実機未試験）：

- probe の flags が両方 0 の起動では、`EpiGpuProbeStep` / `GpuSessionStep` と LastStep を書き換えない。通常の probe 終了時は、実際の step を Device Parameters の `EpiGpuProbeLastStep` / `GpuSessionLastStep` に保存して flush してから `EpiGpuProbeStep=0xFFFF` を書く。既に 0xFFFF または未記録の場合は LastStep を上書きしない。保存 / flush に失敗した場合も、実際の step を 0xFFFF に置き換えない。
- W-2b の起動中は、self-test / mailbox open も `EpiGpuProbeStep` に記録する。handover を signal した後の 0x2247 まで probe 側に残し、その後 `GpuSessionStep=0x2248` に切り替える。停止・再起動後は、まず両方の現在の step を読み、probe step が 0xFFFF なら LastStep も読む。
- 追加 / 既存の主な step（いずれも Device Parameters に保存・flush）：

| step（16 進） | 意味 |
| --- | --- |
| 1A30 → 1A45 → 1A46 | V-1 trace の保存開始 → 保存・flush 完了、5 秒 hold の直前 → hold 完了 |
| 1A31 / 1A38〜1A3C | V-1 の画面復元開始 / 256 KB ごとの復元位置（計 5 区間） |
| 1A32 / 1A40〜1A44 | 復元結果の照合開始 / 256 KB ごとの照合位置 |
| 1A33 / 1A34 / 1A35 / 1A36 | 復元・照合完了 / framebuffer unmap 完了 / backup free 完了 / GX map 解放完了 |
| 1B33〜1B35、1C33〜1C35、1D33〜1D35、1E33〜1E35、1F33〜1F35、2033〜2035、2133〜2135 | A-1〜B-1 の各段の復元・照合完了 / framebuffer unmap 完了 / backup free 完了 |
| 2240 / 2241 | P-2 self-test の呼び出し前 / cleanup を含めて戻った後 |
| 2306 / 2307 / 2308 / 2309 | P-2 の CPU による画面復元開始 / 復元完了 / framebuffer unmap 完了 / self-test のメモリ解放完了 |
| 2242 / 2243 | P-2 mailbox open の前 / 後 |
| 2244 / 2245 | W-2b mailbox open の前 / 後 |
| 2246 / 2247 / 2248 | handover signal の前 / 後 / session 用の key に切り替えた後 |

- 復元・unmap・free の途中で breadcrumb の保存に失敗しても、必要な画面復元と解放は続ける。handover 前の保存失敗では handover を行わない。ホスト検証には新しい step の順序 / key の確認と保存失敗の注入を追加した。

v127：FSR の FORMAT と、保持された FAR / FSYNR の扱いを修正（実機未試験）：

- v126 までの W-2b は CB0 の FSR/FAR と CB1 の FSR/FAR を 0 と比べていた。しかし、この GPU で従来から観測されている FSR=0x400 は FORMAT[10:9] だけで、fault ではない。FAR=0x0001F634EFE73FD7 / FSYNR0=0x000F001B も fault がなければ古い値を保持し得る。この値を読んだだけで preflight が失敗する判定は誤りだった。
- `EPI_SMMU_FSR_FAULT_MASK=0xC00001FE`（MULTI / SS と bit[8:1] の fault indicators）で判定する。FORMAT[10:9] はこの mask に入れない。CB0 / CB1 とも送信前に fault ビットがあれば拒否し、送信後にも同じ判定を行う。FAR の上下 word と FSYNR0 は 0 を要求せず、送信前後の snapshot が同じかを確かめる。global も sGFSR が 0 であることと syndrome の前後一致を分けて判定する。fault の clear / acknowledge 書き込みは追加しない。
- `EpiSmmuVerifyWddmBoot` は TTBR0 / TCR / MAIR の検査を維持し、CB1 は FSR の fault ビットだけを見る。CB1 の FAR / FSYNR の前後比較は、W-2b の bank ごとの snapshot で行う。`EpiSmmuQueryBankFault` で CB0 または W-2b の CB1 を読み、FSR と FAR 上下 / FSYNR0 を再読して、変化中の snapshot を受け入れない。
- ジョブの FSR/FAR/FSYNR と RPTR/WPTR は送信前から記録する。そのため、fault の preflight で拒否された場合でも、0 の初期値だけにはならない。送信後の fault snapshot も、エラーで戻る前に可能な範囲で採取する。
- `GpuWddmMmuFault`（REG_BINARY、version 1、120 byte）を追加。送信前の両 bank と global の生の値を保存・flush してから WPTR を publish し、送信後にも更新する。既存の 64 byte のジョブと WddmTrace version 16 の layout は変えない。保存に失敗した場合は成功扱いにせず、送信前なら ring に投入しない。

| byte offset | 内容 |
| --- | --- |
| 0 / 4 | Version=1 / Bytes=120 |
| 8 / 12 | BeforeValid / AfterValid。bit0=CB0、bit1=CB1、bit2=global。全採取成功なら 7 |
| 16 / 32 | 送信前の CB0 / CB1。各 16 byte は FSR、FAR low、FAR high、FSYNR0 の順 |
| 48 / 64 | 送信後の CB0 / CB1。同じ 16 byte の並び |
| 80 / 96 | global の送信前 / 後。各 16 byte は sGFSR、sGFSYNR0/1/2 |
| 112 / 116 | BeforeStatus / AfterStatus（読み取りの NTSTATUS）。未実施は STATUS_NOT_FOUND |

- ホスト検証：FORMAT=0 / 0x200 / 0x400 / 0x600 と、古い非ゼロ FAR / FSYNR を両 bank に与えた正常系を確認。bit[8:1] / 30 / 31 の各 fault を、両 bank・送信前 / 後に注入すると失敗すること、FAR low / high / FSYNR の変化も失敗すること、送信前診断が保存されること、診断保存失敗を成功扱いにしないことを確認した。SMMU / GMU の既存テスト、ARM64 Release build、stack check も合格。
- FSR の各 bit の定義は [Linux arm-smmu.h](https://raw.githubusercontent.com/torvalds/linux/v6.12/drivers/iommu/arm/arm-smmu/arm-smmu.h) をハードウェアの事実として確認した。コードの取り込みは行っていない。

v127 の実機結果（2026-11-15）：preflight は通過、CP が ring 先頭付近で停止して timeout：

- 手順：PC で署名し、v127（DriverVer 20.0.2.127）を DOD のまま配置した。電話を再起動（10:08:18 起動）。§9.21.95 の設定（Services\Epinephrine の `EpiWddmMode=2`、`EpiWddmProfile=2`、Device Parameters の `EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2=0x1FFF`）を入れてから、`pnputil /restart-device` を 1 回だけ実行した（4 秒）。ETW（EpiDxg → `C:\Epinephrine\dxg.etl`）は restart の前に開始した。
- step の推移：`EpiGpuProbeStep` は 1A45 → 1B46 → 1B30 → 1D19 → 1E30 → 1F30 → 2030 → FFFF。約 40 秒で WDDM の handover まで進んだ。`EpiGpuProbeLastStep=0x3FF` / `GpuSessionLastStep=0x22FF` は v126 の試験と同じ値のままで、今回の終了 step は残っていない（v126 の LastStep の保存条件と合わない可能性があり、要確認）。
- 起動：`GpuWddmRequested=1`、`GpuWddmReady=1`、`GpuWddmStartStatus=0`、`WddmMode=2`。
- 最初の W-2b ジョブ（`GpuWddmMmu` と `WddmTrace` v16 の `W2Last` が一致）：

| 項目 | 値 |
| --- | --- |
| RootPa / Generation | 0x1B60DC000 / 0 |
| GpuVa | 0（FLUSH_TLB による TLB-only ジョブ） |
| Pattern | 0x57324231 |
| Status | **0xC00000B5**（STATUS_IO_TIMEOUT。`GmuW2Run` の 100 ms 待ち、`Cp.Reason=16`） |
| Checks | **1**（preflight は通過。bit1 の boot root への復帰は未到達） |
| FSR / FAR / FSYNR0 | 0x400 / 0x0001F634_E7EF7FD7 / 0x000F001B（CB0 の古い値。fault ビットなし） |
| Rptr / Wptr | **1** / **1447** |

- `GpuWddmMmuFault`（version 1、120 byte）：BeforeValid=7、AfterValid=7、BeforeStatus=0、AfterStatus=0。
  - CB0 は送信前・送信後とも FSR 0x400、FAR 0x0001F634_E7EF7FD7、FSYNR0 0x000F001B。
  - CB1 は送信前・送信後とも FSR 0x400、FAR 0x0001EDB2_6EEFF17F、FSYNR0 0x000F097D。
  - global（sGFSR / sGFSYNR0/1/2）は送信前・送信後とも 0。
  - どちらの bank にも fault ビットはなく、FAR / FSYNR も前後で変化していない。SMMU では fault が起きていない。
- `WddmTrace` v16：`W2Attempts=1`、`W2Good=0`、`W2CacheCleans=191`、`W2WritesGood=0`（`W2LastWrite` は空）、`W2Disabled=1`。
- session：`GpuSessionState=2`（停止）、`GpuGmuNtStatus=0xC00000B5`、`GpuGmuStatus=0xF`、`GpuGmuKeepCx=0`。停止時の SMMU 復元は KeepCx に進まなかった。
- システム：WDDM は CPU 経路で動き続けた。dwm と LogonUI は生存し、再起動していない。新しい minidump もない（最新は v126 前の `111526-9171-01.dmp`）。session 停止の直後に WinRM が一度だけ接続に失敗したが、10 秒以内に戻った。

解析：

- ジョブの位置：packet は 30 DWORD（`epi_gmu.cxx:7545-7553`）。Wptr=1447 は `target=(pos+30)%4096` なので pos=1417 = 1363+9×6+W2Extra(0)。preflight（`epi_gmu.cxx:7529`）は Rptr / shadow / Wptr がすべて 1417 で、idle であることを確認してから通過している。
- `J->Rptr` は `GmuP1Live` が読む CP_RB_RPTR（CP page の `cp+6`）の値。送信後には 1417〜1447 のどこかになるはずなのに、**1** になった。CP は ring の今回の packet を処理しておらず、ring の先頭（offset 0）から 1 DWORD だけ進んだ位置にいる。完了マーカー（`0x7FC0` の `*done`）も 2 にならなかった（1 にもなっていない可能性が高いが、値は記録されていない）。
- preflight の通過から WPTR の書き込み（`epi_gmu.cxx:7564`）までの間に CP の状態を変えているのは、`GmuW2Bases(X,0xFFFFFFFF)`（`epi_gmu.cxx:7452`、呼び出しは `:7561`）だけである。これは CP が動作中（idle だが SQE は走っている）の状態で、CP page の次の 3 レジスタの上位 word を書き換える。
  - `0x31`：CP_SQE_INSTR_BASE_HI
  - `1`：CP_RB_BASE_HI
  - `5`：CP_RB_RPTR_ADDR_HI
- 初期化時にこれらを書いているのは G-1 の `GmuG1Registers`（`epi_gmu.cxx:1441`、`{0x830,0x831,0x800,0x801,0x802,0x804,0x805}` を CP 起動前に書く）だけである。P-1 / P-2 / W-1 などの既存の段は、CP の動作中に base を変えたことがない。
- SMMU 側の TTBR1 の設定（`epi_smmu.cxx:474-480`）：CB0 は TCR2 `0x38011`（PASize 36 bit、AS=16 bit ASID、SEP=7 = UPSTREAM）、TCR `0xA020201C`、TTBR0 と TTBR1 はどちらも boot root（ASID1）、MAIR0 `0x44`。TTBR1 の範囲（T1SZ=32 なので上位 4 GB）には、`0xFFFFFFFF70000000` / `0xFFFFFFFF70010000` / `0xFFFFFFFF70020000` が入る。alias の page walk で失敗したなら、CB0 に translation fault が残るはずである（CFRE=1、`epi_smmu.cxx:504-507`）。しかし fault ビットは 0 だった。

仮説（いずれも [I]、実機で確認していない）：

- A（本命）：CP の動作中に CP_RB_BASE（上位 word）を書くと、CP が ring を再初期化し、RPTR が 0 に戻る。その後、CP は ring 先頭の古い内容（G-1 / P-1 の初期 packet）を 1 DWORD 読んだところで止まった。Rptr=1 と、今回の packet が実行されていないことの両方を説明できる。Linux の a6xx でも、`CP_RB_BASE` / `CP_RB_RPTR_ADDR` / `CP_SQE_INSTR_BASE` は `a6xx_hw_init` の中で CP を起動する前にだけ書かれていて、動作中に書き換える経路はない（[Linux a6xx_gpu.c](https://raw.githubusercontent.com/torvalds/linux/v6.12/drivers/gpu/drm/msm/adreno/a6xx_gpu.c) の hw_init / cp_init。コードは取り込んでいない）。
- B：SQE_INSTR_BASE の上位 word を動作中に書き換えたことで、SQE の命令取り込み（jump table / overlay の再読込）が壊れた。A と同時に起きていても不思議ではない。
- C（可能性は低い）：TTBR1 の alias を経由した CP の fetch が届いていない。ただし SMMU fault は 0 で、TCR2.SEP=UPSTREAM と上位 49 bit の扱い（`GmuW2Bases` の readback mask `0x1FFFF`）も矛盾しない。A / B を除いたあとで確認すればよい。

次の版への提案（GMU / CP の実装はユーザー担当。ここでは仕様だけを書く）：

1. CP の動作中に base を切り替えるのをやめる。W-2b を opt-in したときは、G-1（`GmuG1Registers`）で CP を起動する前に、SQE / RB / RPTR_ADDR の上位 word を最初から `0xFFFFFFFF`（TTBR1 alias）にする。TTBR1 に boot table を入れるのは SMMU の設定（`EpiSmmuConfigureWddm`、`epi_gmu.cxx` の `W2b ? EpiSmmuConfigureWddm(...)` の箇所）なので、G-1 より前に TTBR1 が有効になっている順序かどうかを確認する。
   - こうすると、`GmuW2Run` の前後にある `GmuW2Bases(X,hi)` / `GmuW2Bases(X,0)` は不要になる。TTBR0 を WDDM root に切り替えても、CP 自身の mapping（TTBR1）は変わらない。
   - IB（`0x70017E00`）と完了マーカー（`0x70017FC0`）は、すでに packet の中で上位 `0xFFFFFFFF` を使っているので、そのままでよい。
   - 既存段（P-1 / P-2 / W-1 など）の packet の中にある低位 IOVA（`0x7001xxxx` で上位 0）は、TTBR0 が boot root の間は従来どおり動く。TTBR0 を切り替えている間に低位 IOVA を参照する packet がないことだけを確かめればよい。
2. A を直接確かめるための診断（1 の前に入れても、1 と同時でもよい）：`GmuW2Bases(X,hi)` の直後、WPTR を書く前に、CP_RB_RPTR（`cp+6`）・RPTR shadow・CP_SQE の状態を 1 回読んでジョブに記録する。この時点で RPTR が 0 または 1 になっていれば、base の書き換え自体が原因（A）だと確定する。TTBR0 を切り替えない形（packet を `CP_NOP` だけにする）で `GmuW2Bases(hi)` → WPTR を試すと、B / C と分けられる。
3. 失敗時に残す値：timeout のときにも `*done`（`0x7FC0`）、CP_RB_RPTR、shadow、`CP_IB1_REM_SIZE`（`cp+0x12A`）、RBBM_STATUS（`gpu+0x210`）を `GpuWddmMmuFault` かジョブの trace に残す。今回は Rptr / Wptr しか分からなかった。
4. LastStep：今回の probe 終了で `EpiGpuProbeLastStep` / `GpuSessionLastStep` が更新されなかった理由を確認する（v126 の「既に 0xFFFF または未記録なら上書きしない」の条件に、今回の経路が当てはまっていないか）。

実機の状態：電話は WDDM mode（session 停止、W-2b 無効化済み）のまま。次の試験の前に再起動する（GX を使う試験の前は毎回再起動する規則）。PC 側の取得物は scratchpad の `WddmTrace_v127a.bin`、`mmu_v127a.bin`、`mmufault_v127a.bin`、`session_v127a.bin`、`steps_v127.txt`。

v128：CP の base を G-1 から固定し、timeout の診断を追加（実機未試験）：

- v127 の RPTR=1 の原因は、まだ A / B / C のどれかと確定していない。まず動作中の base 書き換えを除く。W-2b のときだけ `GmuG1TraceInit` が SQE / RB / RPTR_ADDR の上位 word をすべて 0xFFFFFFFF にする。`GmuG1Registers` が CP 起動前にこれを書き、低位は従来の 0x70000000 / 0x70010000 / 0x70020000 のまま。W-2b 以外は上位 0 のまま。
- 起動順は `EpiSmmuEnable` → CM3 起動 / HFI / GX 設定 → G-1 (`GmuG1Registers`) → G-2 (`GmuG2Start` の SQE 起動 / ME_INIT)。従って G-1 より先に TTBR1 が有効になっている。さらに高位 base を書く G-1 の直前に `EpiSmmuVerifyWddmBoot` で TCR / MAIR / TTBR0 / TTBR1 を確かめる。readback の比較は高位 register の実装 VA bit（0x1FFFF）で行い、予約 bit の RAZ を許容する。
- `GmuW2Bases` とその往復呼び出しを削除した。W-2b ジョブの preflight では base の高位を読むだけにし、高位 alias で起動されていなければ投入しない。完了後も base は変えない。TTBR0 を切り替えている間の IB と完了マーカーは従来どおり高位 alias。既存の G-2〜P-2 は TTBR0=boot root の間に実行し、その途中の低位 IOVA は boot mapping で参照できる。
- この版では、動作中の base 書き換えを再現する診断や CP_NOP 専用の実機モードは追加していない。高位 base で G-2〜P-2 が通るかを最初に見る。v128 の WDDM handover が成立すれば、W-2b の root 切り替えより前に、その base で SQE / ring / shadow と P-2 self-test が動いたことになる。A と B の個別の確定は別の試験が必要。
- `GpuWddmMmuCp`（REG_BINARY、version 1、96 byte）を追加。WPTR を publish する直前と、待ちが終わった直後（timeout を含む）に採取・保存する。`GpuWddmMmu`（64 byte）、`GpuWddmMmuFault`（120 byte）、WddmTrace v16 の layout は維持する。

| byte offset | 内容 |
| --- | --- |
| 0 / 4 | Version=1 / Bytes=96 |
| 8 / 12 | BeforeValid / AfterValid。bit0=RAM の done と最後に採取した RPTR/WPTR/shadow、bit1=live MMIO。全採取なら 3 |
| 16 / 56 | 送信前 / 後の状態。各 40 byte、以下の 10 DWORD |
| 状態内 +0 / +4 / +8 | RPTR / WPTR / RPTR shadow |
| 状態内 +12 / +16 / +20 | CP_IB1_REM_SIZE (cp+0x12A) / RBBM_STATUS (gpu+0x210) / done (ring+0x7FC0) |
| 状態内 +24 | CP_SQE_CNTL (cp+8) |
| 状態内 +28 / +32 / +36 | SQE_BASE_HI / RB_BASE_HI / RPTR_ADDR_HI |

- Reason18（RPTR 範囲外）のときや GX が live でないときは、追加の GX read をせず bit1 を立てない。その場合、未採取の MMIO 値は 0xFFFFFFFF。timeout でも安全に読める場合は上記の値を保存する。
- LastStep のコードを確認した。`EpiGpuCxTest` は終わりに必ず `EpiGpuStep(...,0x3FF)` を書き、`GmuP1Final` は session 終了時に `GmuStep(...,0x22FF)` を書く。その後に LastStep に退避して 0xFFFF を書くので、v126 と v127 がともに teardown して終了した場合、LastStep が 0x3FF / 0x22FF になるのはコードと整合する。同じ数値だけでは、今回保存されなかったとは断定できない。
- v128 は LastStep の保存時に `EpiGpuProbeLastStepCount`（DWORD、終了処理ごとに +1）と `EpiGpuProbeLastStepTime`（QWORD、KeQueryInterruptTime の起動後 100 ns 単位）を保存・flush する。これで同じ LastStep が再度保存されたことを見分けられる。未 armed の起動ではこれらも変更しない。保存に失敗したときは従来と同じく 0xFFFF を書かない。
- ホスト検証：W-2b の G-1 の高位 base / TTBR1 検証、予約 bit を落とした readback、実行中の base write を禁止する peer、正常完了と timeout 時の状態採取を確認した。LastStep は 0x3FF / 0x22FF が続けて保存されても count / time が更新され、保存失敗時は現在の step が保持されることを実コード抽出テストで確認した。SMMU / GMU テスト、ARM64 Release build、stack check も合格。電話への配置・署名・v128 の実機試験は行っていない。

v128 の実機結果（2026-11-15）：W-2b 成功（GPU による WDDM allocation への書き込みと CPU 照合が通った）：

- 手順は v127 と同じ。v128（DriverVer 20.0.2.128）を配置し、再起動（10:32:11 起動）してから設定を入れ、`pnputil /restart-device` を 1 回実行した。
- step：1B08 → 1B4C → 1C30 → 1E30 → 1F43 → 2043 → `EpiGpuProbeStep=0x2247`、`GpuSessionStep=0x2400`。高位 alias の base で G-2〜P-2 が通り、handover が成立した。
- 起動：`GpuWddmReady=1`、`GpuWddmStartStatus=0`、`GpuSessionState=1`（試験中ずっと生存）、`WddmMode=2`。dwm / LogonUI は生存し、新しい minidump もない。
- `WddmTrace` v16：`W2Attempts=45`、`W2Good=45`、`W2CacheCleans=173`、**`W2WritesGood=1`**、`W2Disabled=0`。
  - `W2LastWrite`：root 0x17A99D000 / gen 1、**GpuVa 0x210000**、Pattern 0x57324231、Status 0、**Checks 0xF**、Rptr / Wptr 1591。
  - `W2Last`（= `GpuWddmMmu`、最後の TLB-only）：root 0x17A99D000 / gen 1、GpuVa 0、Status 0、Checks 7、Rptr / Wptr 3343。
- `GpuWddmMmuFault`：Before / AfterValid とも 7、両方の Status が 0。CB0 は FSR 0x400 / FAR 0x0001F634_EFE77FD7 / FSYNR0 0x000F001B、CB1 は FSR 0x400 / FAR 0x0001E5F2_6AEF757F / FSYNR0 0x0006097D で、どちらも前後で変化なし。global は 0。
- `GpuWddmMmuCp`（最後のジョブ）：Before / AfterValid とも 3。
  - 送信前：RPTR / WPTR / shadow 0xCF1、IB1_REM 0、RBBM_STATUS 1、done 0、SQE_CNTL 1。
  - 送信後：RPTR / WPTR / shadow 0xD0F（+30 DWORD）、IB1_REM 0、RBBM_STATUS 1、**done 2**、SQE_CNTL 1。
  - SQE / RB / RPTR_ADDR の上位 word は、前後とも 0x1FFFF（0xFFFFFFFF の実装 bit）。
- 結論：CP の base を最初から TTBR1 alias に置けば、CP_SMMU_TABLE_UPDATE による TTBR0 の WDDM root への切り替え、IB からの CP_MEM_WRITE、boot root への復帰が通る。v127 の RPTR=1 は、動作中の base 書き換えが原因だった可能性が高い（A と B のどちらかは未確定）。
- 停止前の WddmTrace（v16）：PtBad 0、PtPaBad 0、WalkBadDesc 0、PtUpdates 200 / PtEntries 61539、FLUSH_TLB 46 / TlbFlushes 46、SubmitCommandVirtual 53（LastSubmit / LastDoneFence 53）、Flips 10、PresentFlip 7、VsyncNotifies 4983。従来から出ている VaWalkFail 3（最後は VA 0x210000 の level 0）と PagingError 6 は残っている。ETW は `dxg_v128a.etl`（37 MB）として回収済みで、まだ解析していない。
- 停止の確認：probe の flags が 0、`EpiWddmMode` が 0 に戻っていることを確かめてから、`pnputil /restart-device` を 1 回実行した（3 秒）。DOD で起動し直し（`WddmMode=0`）、GX を使う起動は行っていない。
  - `GpuSessionState=2`、`GpuGmuKeepCx=0`、`GpuGmuNtStatus=0`、`GpuGmuStatus=0`、`GpuGmuDisableStatus=0`、`GpuGmuFaultStatus=0`、RSCC / GBIF / clock の各 RestoreStatus はすべて 0、`GpuSmmuBadWrite` は空。teardown と SMMU の復元は KeepCx に進まずに完了した。
  - `EpiGpuProbeLastStep=0x3FF`、`EpiGpuProbeLastStepCount=1`、`EpiGpuProbeLastStepTime=5645145699`（起動後 564.5 秒で、restart の時刻と合う）、`GpuSessionLastStep=0x22FF`。v128 の count / time で、終了処理が今回実際に保存したことを確認できた。
  - restart 後も dwm / LogonUI は生存し、新しい minidump はない。`ProbeStatus` / `GpuProbeStatus` は 1 だった（DOD で probe が armed されていない起動の値と見ている [I]）。
- 未確認：ETW の解析、VaWalkFail / PagingError の残りの原因。取得物は scratchpad の `Mmu_v128a.bin`、`Fault_v128a.bin`、`Cp_v128a.bin`、`Trace_v128a.bin`、`steps_v128.txt`。

#### 9.21.96 W-3 の分け方と W-3a の仕様：WDDM の fence を CP で完了させる（仕様のみ、未実装）

**W-3 の分け方：** W-2 では、page table の形式（W-2a）と、CP が TTBR0 を WDDM の root に切り替えて書き込めること（W-2b、v128）を確かめた。しかし、WDDM の DMA の完了は今も CPU engine（`EpiWddmRunQueue`、`epi_wddm.cxx:826`）がその場で通知している。W-3 では、この完了を本物の CP に置き換える。paging の fill / copy（W-2 の残り）も同じ投入の経路に乗るので、W-3 の中に入れる。

| 段 | 内容 | 担当 |
|---|---|---|
| W-3a | WDDM の各 submission の fence を、GPU owner thread が CP の ring に置き、CP が fence を書いたのを見てから DXGK に完了を通知する。完了は polling で確かめる。仕事そのもの（paging の記録）は今までどおり CPU が行う | CP 側：ユーザー、DXGK 側と mailbox：私 |
| W-3b | IRQ 332 による fence の割り込み。ISR → DPC → `DxgkCbNotifyInterrupt` / `NotifyDpc`。polling をなくし、複数の submission を同時に GPU に置く | IRQ / CP の設定：ユーザー、ISR / DPC：私 |
| W-3c | paging buffer（`VIRTUAL_FILL`、`VIRTUAL_TRANSFER`）の中身を CP の fill / copy で実行する。CPU の実行を止める | packet：ユーザー、記録の形式と BuildPagingBuffer：私 |
| W-3d | preemption の宣言と TDR（`ResetFromTimeout` / `RestartFromTimeout` で GPU を reset して再起動） | reset の手順：ユーザー、DDI：私 |

render の DMA buffer の中身を CP で実行する（UMD が作る PM4 の IB）のは、UMD 側が PM4 を出すようになる W-5 / W-6 で扱う。いまの UMD の submission は render の中身を持たない（`RenderNonEmpty=0`）。

**W-3a の目的：** WDDM の fence の完了を、CPU engine の即時通知から、CP が実際に書いた fence の値に基づく通知へ置き換える。W-3a で確かめたいのは次の 3 つ：

- DWM が動いている間、すべての submission（v128 の試験では paging の submission が 53 件）の fence が CP を通って順に完了し、dxgkrnl が待ちきれずに TDR を起こさないこと。
- 1 件ごとの待ち時間（CPU の仕事を終えてから、CP の fence を見るまで）が実用になる範囲（目標は平均 1 ms 未満）であること。
- CP が失敗しても、DWM を止めずに CPU engine に戻れること。

**前提：** v128 の W-2b の起動（`EpiWddmMode=2`、`Profile=2`、`EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2` の W-2b bit）。W-3a の opt-in は別の bit にする（案：`EpiGpuProbe2` の bit13 = 0x2000、W-2b を前提とする。名前と値はユーザーが決める）。opt-in がない起動では、今の CPU engine の動きを 1 bit も変えない。

**仕事は CPU が先に終える：** W-3a では、submission の仕事（paging の記録の実行）を今までどおり WDDM worker が CPU で行い、その後で CP に fence を置く。CP が失敗した場合でも仕事自体は終わっているので、CPU engine による通知に切り替えれば、データを壊さずに続けられる。この性質を W-3a の安全策の中心にする。

**流れ（1 件ずつ、同時に GPU に置くのは 1 件だけ）：**

1. WDDM worker（`EpiWddmRunQueue`）が queue から submission を取り出し、`EpiWddmExecute` で CPU の仕事を行う（今と同じ）。
2. W-3a が有効なら、worker は通知の代わりに W-3 の mailbox に job を 1 つ置き、GPU owner の wake event を signal して、完了 event を待つ。
3. GPU owner thread は job を取り、ring に次の packet を置いて WPTR を進める（packet の詳細はユーザーが決める。以下は意図だけ）：
   - paging：root は切り替えない（boot root のまま）。fence の書き込みだけ。
   - render / present：W-3a では IB を実行しないので、root の切り替えも行わない。W-5 で IB を足すときに、W-2b と同じ `CP_SMMU_TABLE_UPDATE` で context の root に切り替え、IB の後で boot root に戻す。
   - fence の書き込み：W-2b の完了マーカーと同じ `CP_EVENT_WRITE`（event 4、CACHE_FLUSH_TS）で、owner が持つ fence page（TTBR1 の高位 alias、NC）に 32 bit の通し番号 `Seq` を書かせる。CACHE_FLUSH_TS は、それより前の CP の仕事が終わってから値を書く。W-3b 以降で IB を足しても、同じ順序の保証が使える。
4. GPU owner は fence page を polling し（W-2b と同じく 20 µs 間隔）、値が `Seq` になったら job に結果を書き、`EpiW3Complete` で worker の完了 event を signal する。100 ms 以内に値が来なければ job を失敗にし、session を止める（W-2b と同じ扱い）。
5. worker は完了 event を受けて、成功なら今のコードと同じ順番で `LastDoneFence` を更新し、`DXGK_INTERRUPT_DMA_COMPLETED` を `EpiWddmNotify`（`DxgkCbSynchronizeExecution` → `DxgkCbNotifyInterrupt` + `DxgkCbQueueDpc`）で通知する。DXGK への呼び出しは worker だけが行い、GPU owner thread からは呼ばない。
6. job が失敗した場合（または mailbox が閉じている場合）、worker は `W3Disabled=1` にして CPU engine に戻り、その submission を含めて今までどおりすぐに通知する。仕事は CPU で終わっているので、fence を飛ばす必要はない。

**待ち時間の扱い：** いまの GPU owner の loop は、要求が来たときと 100 ms の timeout でしか起きない（`EpiGpuSessionWaitRequest(100)`、`epi_gmu.cxx` の session loop）。W-2b の job は、この timeout の後で拾われることがある。W-3a は submission ごとに通るので、mailbox に job を置いたときに owner を起こす wake（例：`EpiGpuSessionWaitRequest` の戻り値に「W-3 の job」を足す）が必要。heartbeat の投入とは同じ ring を共有するので、heartbeat と W-3 の packet の順番は owner thread の中で直列にする。

**mailbox（DXGK 側、私が書く）：** W-2b の `g_W2*`（`epi_wddm.cxx:185-230`）と同じ形の、1 件だけの受け渡しにする。新しい header `epi_w3.hxx` に、job を 64 byte で定義する。

| byte offset | 型 | 内容 | 書く側 |
|---|---|---|---|
| 0 | ULONGLONG | `Seq`（W-3 の job の通し番号。1 から） | worker |
| 8 | ULONGLONG | `RootPa`（context の root。W-3a では記録だけ） | worker |
| 16 | ULONGLONG | `Generation`（root の世代） | worker |
| 24 | ULONG | `SubmissionFenceId` | worker |
| 28 | ULONG | `Kind`（0 = paging、1 = render、2 = present） | worker |
| 32 | ULONG | `Flags`（bit0 = root を切り替える。W-3a では常に 0） | worker |
| 36 | NTSTATUS | `Status`（置くときは STATUS_PENDING） | owner |
| 40 | ULONG | `FenceSeen`（最後に読んだ fence page の値） | owner |
| 44 / 48 | ULONG | `Rptr` / `Wptr`（完了時。失敗時は最後に読んだ値） | owner |
| 52 | ULONG | `GpuUs`（WPTR を書いてから fence を見るまでの µs） | owner |
| 56 | ULONGLONG | 予約（0） | － |

関数の形も W-2b に合わせる：`EpiW3Open` / `EpiW3Take` / `EpiW3Complete` / `EpiW3Close`。Close は GPU の detach の後に呼び、待っている job を STATUS_CANCELLED で完了させる。W-3a の job は WDDM の root / data を GPU に渡さない（paging は boot root、render は IB なし）。そのため W-2b と違って、timeout の後でも worker が root を解放しても安全である。ただし、W-5 で IB を足すときは W-2b と同じ「detach まで待つ」規則に戻す。

**診断（DXGK 側）：** `WddmTrace` を version 17 にして、次を末尾に足す。

- `W3Jobs`、`W3Good`、`W3Fallback`（CPU engine で通知した件数。opt-in 後）、`W3Disabled`
- `W3SumUs` / `W3MaxUs`（worker が job を置いてから完了 event を受けるまで）、`W3GpuSumUs` / `W3GpuMaxUs`（owner の `GpuUs`）
- `W3Last`（最後の job、64 byte）、`W3LastBad`（最初に失敗した job、64 byte）

owner 側の診断（fence page の値、ring の位置、fault の snapshot など）は、W-2b の `GpuWddmMmuCp` / `GpuWddmMmuFault` と同じ形で、ユーザーが決める。

**実機の合格条件：**

- 起動の条件は v128 と同じで、`GpuWddmReady=1`、`GpuSessionState=1`。
- DWM / LogonUI が動き、画面が今と同じように出る（W-3a は表示の経路を変えない）。
- opt-in の後、`W3Jobs = W3Good` で、`W3Fallback=0`、`W3Disabled=0`。`DmaCompleted` と `LastDoneFence` が今までどおり増え、`LastSubmitFence = LastDoneFence` に追いつく。dxgkrnl の TDR（`ResetFromTimeout` の呼び出し）がない。
- `W3SumUs / W3Jobs` が 1 ms 未満を目標にする。超える場合は wake の経路を見直す（W-3b の割り込みで解決する問題かどうかを分ける）。
- SMMU の fault ビットがなく、heartbeat が続き、停止時に `KeepCx=0` で終わる。
- 失敗の注入（ホスト試験）：owner が job を失敗させたときに CPU engine に戻り、fence が飛ばずに完了すること。mailbox が閉じた後の submission がすぐに完了すること。

**分担：**

- 私：`epi_w3.hxx`、`epi_wddm.cxx` の mailbox と `EpiWddmRunQueue` の切り替え、CPU engine への戻り、`WddmTrace` v17、`tools/decw1.py` の v16 / v17 の decode、ホスト試験の DXGK 側。
- ユーザー：owner thread での job の受け取りと wake、ring の packet、fence page の確保と TTBR1 alias への map、polling と timeout、session の停止、owner 側の診断。

**範囲外（W-3a ではやらない）：** IRQ 332 と ISR（W-3b）、同時に複数の job を GPU に置くこと（W-3b）、paging の中身の CP での実行（W-3c）、TDR と reset（W-3d）、render の IB（W-5）。

W-3a の DXGK 側の実装（v129 用、実機は未試験。owner 側はユーザーが実装中）：

- `src/epinephrine/epi_w3.hxx`（新規）：`EPI_W3_JOB`（64 byte、上の表のとおり）、`EPI_W3_KIND_*`、`EPI_W3_FLAG_ROOT`。`EpiW3Open` / `EpiW3Take` / `EpiW3Complete` / `EpiW3Close` は W-2b と同じ形。`EpiGpuSessionWake()` は宣言だけで、本体は owner 側（`EPI_GMU_PROBE2_W3A=0x2000`、全 flags 0x3FFF もユーザー側の定義）。
- `src/epinephrine/epi_w3_worker.inc`（新規）：mailbox と `EpiW3Fence`、`EpiW3ForgetAfterStop`。`epi_wddm.cxx` が `EpiWddmRunQueue` の直前で include し、ホスト試験も同じファイルを include する。
  - worker は `EpiWddmExecute` の直後、fence を報告する前に `EpiW3Fence` を呼ぶ。owner が一度も `EpiW3Open` していない adapter では何もしない（数えもしない）。DXGK 側は flags を読まない。
  - job を公開して lock を外した後、PASSIVE_LEVEL で `EpiGpuSessionWake()` を呼び、完了 event を 1 秒待つ。timeout のときは lock の下で要求を取り下げる。取り下げに負けた（Complete / Close が先に来た）場合は、event を待ってから確定した job を使う。後から来た Complete は、要求がないか `Seq` が違うので何も書かない。
  - 成功の条件は、`Status` が成功で STATUS_PENDING ではなく、`FenceSeen` が `Seq` の下位 32 bit と一致すること。一致しない成功は STATUS_DATA_ERROR として記録する。
  - 失敗（owner のエラー、fence の不一致、timeout、Close による STATUS_CANCELLED）では、最初の失敗を `W3LastBad` に残し、`W3Disabled=1` にする。その fence も含めて CPU engine が今までどおり報告する（`W3Fallback`）。fence は飛ばさない。
  - `EpiWddmStop` は worker の停止後に `EpiW3ForgetAfterStop` を呼ぶ。owner がすでに Close していれば opt-in の記憶を消し、`Seq` を 0 に戻す。
- `WddmTrace` version 17：`W2Disabled` の後に `W3Jobs`、`W3Good`、`W3Fallback`、`W3Disabled`、`W3SumUs`、`W3MaxUs`、`W3GpuSumUs`、`W3GpuMaxUs`、`W3Reserved`（0、8 byte 境界のため）、`W3Last`、`W3LastBad`。暗黙の padding がないことと全体の大きさを `static_assert` で確かめる（v17 は 1200 byte）。
- ホスト試験 `tools/smmu_test/w3_test.cxx`（`build.cmd` に追加）。本物の `epi_w3_worker.inc` を使い、owner は worker の wait の中で真似る。12 項目：opt-in なし、正常（kind / root / Seq / 時間）、fence 不一致、owner のエラー、未取得の timeout、取得後に未完了の timeout と遅れた Complete、待ち中の Close、閉じた mailbox、別 `Seq` の Complete、timeout と競合した完了、停止時の記憶の消去、要求のない Take / Complete。すべて合格。
- ARM64 Release build と stack check：ユーザーの作業中の `epi_gmu.cxx`（未使用の `GmuW3*` が C4505）を避けるため、scratchpad の写しで、owner 側のファイルを ad2c60c の版にし、`EpiGpuSessionWake` の空の仮実装を足して確かめた。build 成功、stack check PASS（最大 frame は従来どおり EpiGpuProbeRun の 1904 byte）。リポジトリの中では、ユーザーの `EpiGpuSessionWake` がそろうまでリンクできない。
- trace の decode：scratchpad の `tools\decw1.py` に v16 / v17 の decode を足した（v128 の trace で、W-2b の値が手で読んだものと一致することを確認）。

v129 の実機結果（2026-11-15）：W-3a 成功。WDDM の fence がすべて CP を通って完了した：

- 手順：v129（DriverVer 20.0.2.129）を配置し、再起動（11:09:26 起動）してから `EpiWddmMode=2`、`EpiWddmProfile=2`、`EpiGpuProbe=0xBFFFFE80`、**`EpiGpuProbe2=0x3FFF`** を入れ、`pnputil /restart-device` を 1 回実行した。約 30 秒で handover（`EpiGpuProbeStep=0x2247`、`GpuSessionStep=0x2400`、`GpuWddmReady=1`、`GpuSessionState=1`）。dwm / LogonUI は生存し、新しい minidump はない。
- 動作中（`WddmTrace` v17、1200 byte）：
  - **W-3a：`W3Jobs=53`、`W3Good=53`、`W3Fallback=0`、`W3Disabled=0`**。`W3Last` は seq 53 / fence 53（paging）、FenceSeen 53、Rptr / Wptr 3575、GpuUs 10。`W3LastBad` は空。
  - `LastSubmitFence = LastDoneFence = DmaCompleted = 53`、`Resets=0`、QueueFull / NotifyFail 0。`ResetFromTimeout` / `RestartFromTimeout` は呼ばれていない（TDR なし）。
  - W-2b も同時に動作：Attempts 43 / Good 43、WritesGood 1（GpuVa 0x210000、Checks 0xF）、Disabled 0。
  - PtBad 0、PtPaBad 0、WalkBadDesc 0、Flips 11。
- owner の `GpuWddmFence`（version 1、432 byte）：State 1、Checks 0x1F、fence IOVA 0xFFFFFFFF70300000 / PA 0x27FF57000、Jobs 53 / Good 53 / Failed 0 / WakeJobs 53、**GPU の時間は平均 11.1 µs、最大 18 µs**、最後の Seq 53。最後の job の CP：RPTR / WPTR / shadow 0xDF2 → 0xDF7（+5 DWORD）、fence page 52 → 53、Polls 1、base の上位 0x1FFFF。CB0 / CB1 の fault ビットなし、FAR / FSYNR は前後で同じ、global 0。FirstBad は初期値（STATUS_NOT_FOUND）のまま。
- 停止（flags が 0 に戻っているのを確かめてから `restart-device`、3 秒）：Jobs / Good 57 / 57、State 3、`LastSubmitFence = LastDoneFence = 57`、`W3Fallback=0`。`GpuSessionState=2`、`GpuGmuKeepCx=0`、NtStatus / DisableStatus / FaultStatus / RSCC・GBIF・clock の RestoreStatus はすべて 0、`GpuSmmuBadWrite` は空、`EpiGpuProbeLastStepCount=2`。DOD に戻り（`WddmMode=0`）、dwm / LogonUI は生存。
- 問題：worker 側の `W3SumUs` / `W3MaxUs` が 0 だった。`EpiW3Fence` が `KeQueryInterruptTime` で測っていたため、クロック tick より短い待ちは 0 になる。tick を超えた job は 1 件もなかったので、平均 1 ms 未満という条件はこの範囲では満たしている。ただし、正確な値は取れていない。`KeQueryInterruptTimePrecise`（100 ns 単位を µs に切り上げ）に直した（v130 用。ホスト試験、scratchpad の写しでの ARM64 build、stack check、SMMU / GMU / w3 の全ホスト試験に合格）。
- 取得物は scratchpad の `Trace_v129a.bin`、`Fence_v129a.bin`（動作中）、`Trace_v129b.bin`、`Fence_v129b.bin`（停止後）、`steps_v129.txt`。

#### 9.21.97 W-3b の仕様：fence の完了を GPU の割り込み（IRQ 332）で受け、複数の job を同時に GPU に置く（仕様のみ、未実装）

**目的：** W-3a（v129）では、fence の完了を owner thread の polling で確かめ、worker は 1 件ごとに完了を待っていた。W-3b では、CP が fence を書いた時点で GPU の割り込みを上げさせ、ISR から dxgkrnl に完了を通知する。また、worker は完了を待たずに次の submission に進み、複数の job を同時に GPU に置く。W-3b で確かめたいのは次の 3 つ：

- IRQ 332（GIC SPI 300、§1 の表）が Epinephrine の `DxgkDdiInterruptRoutine` に届くこと。
- ISR → `DxgkCbNotifyInterrupt`（DMA_COMPLETED）→ DPC → `DxgkCbNotifyDpc` の経路で、すべての fence が順に完了すること。
- 複数の job を同時に GPU に置いても、fence が順番どおりに完了し、取りこぼしも重複もないこと。

**前提：** v129 の W-3a（`EpiGpuProbe2=0x3FFF`）。W-3b の opt-in は別の bit にする（案：bit14 = 0x4000、W-3a を前提とする。名前と値はユーザーが決める）。opt-in がない起動では、W-3a の動きを変えない。

**段階：** 割り込みの経路が未確認なので、3 段に分ける。各段は前の段が実機で通ってから進む。

| 段 | 内容 | 合格の目安 |
|---|---|---|
| W-3b-0 | 割り込みが届くかだけを確かめる。owner が StartDevice の戻った後（session の loop の中、armed にした後）に、IRQ ビット付きの `CP_EVENT_WRITE` を 1 つだけ投入する。armed にする `EpiWddmSyncIsr` は StartDevice が成功して戻るまで使えない（STATUS_DEVICE_NOT_READY）。DXGK の ISR は数えるだけにする。完了の判定は W-3a の polling のまま | ISR が GPU の割り込みとして 1 回以上呼ばれ、割り込みが止まる（storm にならない）。VSync の ISR が今までどおり動く |
| W-3b-1 | 完了の通知を ISR に移す。同時に GPU に置く job は 1 件のまま。owner は polling で完了を待たない（watchdog だけ残す） | すべての fence が ISR の経路で完了する。`W3Fallback=0` |
| W-3b-2 | worker が完了を待たずに次の job を置く。同時に GPU に置く job を最大 N 件（案：8）にする | fence の順序が保たれる。in flight の最大が 2 以上になる |

**仕事は今までどおり CPU が先に終える：** W-3b でも、submission の仕事（paging の記録の実行）は worker が CPU で行ってから job を置く。CP がするのは fence の書き込みだけ。W-3a と同じく、CP が失敗しても CPU engine に戻ればデータは壊れない。ただし W-3b-2 では、GPU に置いたまま完了していない job が残っていることがある。CPU engine に戻るときは、その job の fence より後の fence を先に報告しないこと（後述）。

**割り込みの経路（W-3b-0 から）：**

- GPU 側（ユーザー）：
  - `RBBM_INT_0_MASK`（0x038）で、CACHE_FLUSH_TS（`RBBM_INT_0_STATUS` の bit20、§9.21.9 の G-3b の記録）だけを有効にする。エラー系の bit（CP_AHB_ERROR bit1、CP_HW_ERROR bit9、HANG_DETECT bit23、UCHE_OOB_ACCESS bit24）を有効にするかどうかは、ユーザーが決める。有効にする場合、ISR はそれをエラーとして owner に伝えるだけにする。
  - W-3 の fence の `CP_EVENT_WRITE` に IRQ ビット（event DWORD の bit31。G-3b では 0 にしていた、§9.21.8）を立てる。heartbeat / W-2b / P-2 の packet には立てない。
  - 割り込みの確認と clear（`RBBM_INT_0_STATUS` を読み、立っている bit を clear の register に書く）は、ユーザーが owner 側の関数として書く。clear の register と書き方は、Linux の a6xx の定義で確かめてから決める [U]。
- DXGK 側（私）：`BASIC_DISPLAY_DRIVER::InterruptRoutine`（`bdd.cxx:962`）は、今は `EpiVsyncIsr` しか呼ばない。W-3b では、先に GPU 側の ISR の関数を呼び、次に `EpiVsyncIsr` を呼ぶ。どちらかが自分の割り込みと答えたら TRUE を返す。IRQ 332 と MDP の割り込みが別の線か同じ線かは確かめていない [U]。したがって、両方を毎回確かめる形にする。
- MessageNumber：line-based の割り込みでの `MessageNumber` の値と、3 つの interrupt resource（`Resources` の `irq v81A` / `vB1B` / `vA1B`）のどれが IRQ 332 かは、確かめていない [U]。W-3b-0 の ISR は、`MessageNumber` ごとの呼び出し回数と、GPU 側の関数が「自分の割り込み」と答えた回数を記録する。

**GPU 側の ISR の関数（ユーザーが書く。DXGK 側からは呼ぶだけ）：**

- 形（案）：`BOOLEAN EpiGpuIsr(EPI_GPU_ISR_RESULT* Result)`。DIRQL で呼ばれ、ブロックせず、registry や allocation を使わない。
- 割り込みが GPU のものでない、または GPU が armed でない（後述）ときは、MMIO に触らずに FALSE を返す。
- GPU のものなら、割り込みを確認して clear し、TRUE を返す。`Result` には次を入れる。
  - `FenceSeq`：fence page から読んだ最後の `Seq`（32 bit）
  - `Status`：立っていた bit（INT0 の生の値）
  - `Error`：エラー系の bit が立っていたかどうか
- **armed の規則：** ISR が GPU の MMIO に触ってよいのは、GX が ON で、MMIO の map が有効な間だけである。owner は、GX が ON になって割り込みを有効にした後に armed にする。また、GX を OFF にする前、または map を外す前に armed を外す。armed を外すのは、ISR と同期した状態（下の `EpiWddmSyncIsr`）で行う。そうすれば、armed を外した後に ISR が MMIO に触ることはない。armed の間でも、GX の電源が落ちていないことを ISR が毎回確かめられる軽い方法があるか（MMIO を読まずに済むか）は、ユーザーが決める。
- DXGK 側が用意するもの：`NTSTATUS EpiWddmSyncIsr(BOOLEAN (*Fn)(PVOID), PVOID Ctx)`。`DxgkCbSynchronizeExecution` で、`Fn` を ISR と同じ DIRQL で同期して実行する。owner はこの関数で armed を付けたり外したりする。WDDM adapter がない（DOD の）ときは STATUS_DEVICE_NOT_READY を返す。そのときは armed にしない。

**完了の通知（W-3b-1 から、DXGK 側）：**

- worker は job を置くとき、DXGK 側の小さな表（in flight の表、最大 N 件の ring）に `Seq → SubmissionFenceId` を書き、memory barrier の後で job を公開する。ISR はこの表を lock なしで読む（DIRQL）。表に書くのは worker だけで、ISR は読むだけにする。
- ISR は GPU 側の関数が返した `FenceSeq` から、完了した中で最も新しい job を表で探す。完了した `SubmissionFenceId` を `DXGK_INTERRUPT_DMA_COMPLETED` で `DxgkCbNotifyInterrupt` に渡し、`DxgkCbQueueDpc` を呼ぶ。fence は単調に増えるので、間の job も完了したことになる。dxgkrnl の規則（DMA_COMPLETED は最後に完了した fence を報告する）とも合う。
- `LastDoneFence` の更新と trace の数え上げは ISR で行う（Interlocked）。DPC（今の `BASIC_DISPLAY_DRIVER::DpcRoutine`）は今までどおり `DxgkCbNotifyDpc` を呼ぶ。
- 同じ `FenceSeq` が 2 回来た場合や、表にない値が来た場合は、通知しない。どちらも数えておく（`W3bIsrDup` / `W3bIsrUnknown`）。

**owner の役目（W-3b-1 から、ユーザー）：**

- job を取ったら、W-3a と同じ 5 DWORD（IRQ ビット付き）を ring に置き、WPTR を進める。完了を polling では待たない。
- watchdog：最も古い in flight の job が 100 ms 以内に完了しない場合（fence page の値で判定する）は、W-3a と同じく session を止める。止める前に armed を外す。
- 完了した job は、`EpiW3Complete` で worker 側にも返す（診断のため）。ただし、dxgkrnl への通知は ISR が先に行っている。worker はこの完了を待たない（W-3b-2）。

**mailbox の変更（W-3b-2、DXGK 側と owner 側）：** W-3a の 1 件だけの受け渡しを、N 件の queue にする。`EPI_W3_JOB` の形（64 byte）は変えない。関数の名前と形（Open / Take / Complete / Close）も、W-3a と同じにする。Take は古い順に 1 件ずつ返す。Complete は `Seq` の順に来ることを前提にする（順序が違えば失敗として扱う）。

**CPU engine に戻るとき（W-3b-2）：** job が失敗したとき、または mailbox が閉じたときは、次の順で戻る。

1. 新しい job を置くのを止める。
2. owner の detach を待つ。detach の後、owner は `EpiW3Close` で、GPU に置いたまま完了しなかった job をすべて STATUS_CANCELLED で返す。
3. worker は、返ってきた job の fence を、古い順に CPU engine で報告する（仕事は CPU で終わっている）。その後の submission は今までどおり CPU engine で報告する。

ISR が報告した fence より古い fence を、CPU engine が後から報告しないこと（`LastDoneFence` より大きいものだけを報告する）。

**preemption：** いまの CPU engine は、DMA buffer の境目で preemption を報告している（`DXGK_INTERRUPT_DMA_PREEMPTED`）。W-3b では、GPU に置いた job は取り消さず、完了を待つ。まだ置いていない submission だけを preemption で落とす。報告する `LastCompletedFenceId` は、ISR が最後に報告した fence にする。GPU の中断を伴う本当の preemption は W-3d で扱う。

**診断（DXGK 側）：** `WddmTrace` を version 18 にする。

- ISR：`IsrCalls`、`IsrByMessage[4]`、`IsrGpuOurs`、`IsrVsyncOurs`、`IsrNeither`、`IsrMaxUs`
- 完了：`W3bIrqFences`（ISR が報告した fence の数）、`W3bIsrDup`、`W3bIsrUnknown`、`W3bLastIrqFence`、`W3bInFlightMax`、`W3bDrainFences`（CPU engine に戻るときに報告した fence の数）
- 時間：`W3bSubmitToIrqSumUs` / `MaxUs`（job を置いてから ISR がその fence を報告するまで。`KeQueryInterruptTimePrecise` を使う）

owner 側の診断（armed の状態、INT0 の生の値、watchdog など）は、`GpuWddmFence` を拡張するかどうかも含めて、ユーザーが決める。

**実機の合格条件：**

- W-3b-0：`IsrGpuOurs` が 1 以上で、`IsrCalls` が増え続けない（storm にならない）。VSync の通知（`VsyncNotifies`）が今までどおり増え、DWM の表示が変わらない。
- W-3b-1：opt-in の後、すべての fence が `W3bIrqFences` で報告される。`W3Fallback=0`、TDR なし、`LastSubmitFence = LastDoneFence`。
- W-3b-2：上に加えて `W3bInFlightMax` が 2 以上。`W3bIsrDup` / `W3bIsrUnknown` が 0。停止時に `KeepCx=0` で、armed が外れていること。

**分担：**

- 私：`bdd.cxx` の `InterruptRoutine` の呼び分け、`EpiWddmSyncIsr`、in flight の表と ISR からの DMA_COMPLETED、worker を待たない形と CPU engine への戻り（mailbox の DXGK 側）、preemption の扱い、`WddmTrace` v18、ホスト試験の DXGK 側。
- ユーザー：`RBBM_INT_0_MASK` と IRQ ビット、`EpiGpuIsr`（確認と clear、armed の規則）、owner の非 polling の投入と watchdog、mailbox の owner 側、owner の診断。

**範囲外：** paging の中身の CP での実行（W-3c）、TDR と reset、GPU を中断する preemption（W-3d）、render の IB（W-5）、電源管理（W-7。W-3b の間、GX は session 中ずっと ON の前提）。

W-3b-0 の DXGK 側の実装（v130 の owner 側と合わせて実機で合格。下記）：

- `src/epinephrine/epi_w3b.hxx`（新規）：`EPI_GPU_ISR_RESULT`（12 byte：FenceSeq、Int0、Error、予約 3 byte）、`EpiGpuIsr`（owner 側が実装。DOD / WDDM のどちらでも、この adapter のすべての割り込みで DIRQL で呼ばれる。armed でなければ MMIO に触らずに FALSE）、`EpiWddmSyncIsr(Fn, Ctx, Ret)`（DXGK 側）。
- `EpiWddmSyncIsr`：`bdd.cxx` が StartDevice の成功の最後に `EpiWddmSetIsrInterface(&m_DxgkInterface)` で公開し、StopDevice で GPU session を止めた直後に NULL に戻す。その間だけ `DxgkCbSynchronizeExecution` で `Fn` を ISR と同期して実行する。それ以外のときは `Fn` を呼ばずに STATUS_DEVICE_NOT_READY を返す。IRQL は DISPATCH_LEVEL 以下。
- `BASIC_DISPLAY_DRIVER::InterruptRoutine`（`bdd.cxx`、non-paged）：毎回 `EpiGpuIsr` → `EpiVsyncIsr` の順に呼び、どちらかが TRUE なら TRUE を返す。呼び出しの記録は `EpiWddmIsrRecord`（Interlocked のみ）。記録は driver の load の間ずっと残り、DOD や `EpiWddmStart` の前の割り込みも数える。
- `WddmTrace` version 18（1288 byte）：W3LastBad の後に `IsrCalls`、`IsrByMessage[4]`、`IsrGpuOurs`、`IsrVsyncOurs`、`IsrNeither`、`IsrBoth`、`IsrGpuErrors`、`IsrMaxUs`、`IsrLastGpu`、W-3b-1 / -2 用の `W3bIrqFences`、`W3bIsrDup`、`W3bIsrUnknown`、`W3bLastIrqFence`、`W3bInFlightMax`、`W3bDrainFences`、`W3bSubmitToIrqSumUs` / `MaxUs`（W-3b-0 では 0）。layout は `static_assert` で確かめる。
- 確認：scratchpad の写しで `EpiGpuIsr` の仮実装（常に FALSE）を足し、ARM64 Release build と stack check（PASS、最大 frame は従来どおり 1904 byte）、SMMU / GMU / w3 のホスト試験に合格。scratchpad の `decw1.py` に v18 の decode を足した。リポジトリの中では、owner 側の `EpiGpuIsr` がそろうまでリンクできない。

W-3b-0 の owner 側（v130、ユーザー実装。`src/epinephrine/epi_gpu_irq.cxx`、診断 ABI は [W3B0_OWNER.md](W3B0_OWNER.md)）：`EpiGpuProbe2` bit14（`EPI_GMU_PROBE2_W3B0=0x4000`、全 flags 0x7FFF）。`EpiGpuIsr` と同期 callback 3 つは既定の non-paged `.text`、状態 `g_EpiGpuIrqState` は `.bss`（`tools/check_gpu_irq.ps1` が map で確認）。arm は NOT_READY の間は何もしない → GX 確認 → CLEAR(0x37) に bit20 → 同期 arm → MASK(0x38)=bit20。試し fence は `70460004 80000004 70300004 FFFFFFFF B3000001`（fence page の DWORD1、W-3a の Seq は DWORD0 のまま）。停止はすべて MASK=0 → CLEAR → 同期 disarm の後に GX off / unmap。storm の守りは clear 後も STATUS が残る呼び出しが 32 回を超えたら MASK=0 / Armed=0。

v130 の実機結果（2026-11-15、再起動後 1 回、v130a）：**合格。**

- 手順：`EpiWddmMode=2`、Profile 2、`EpiGpuProbe=0xBFFFFE80`、`EpiGpuProbe2=0x7FFF` → `pnputil /restart-device`。約 30 秒で step 0x2247、WDDM mode 2。flags は自動で 0 に戻った。
- `GpuWddmIrq`：ArmAttempts 1、ArmStatus 0。CLEAR の前後とも STATUS 0、GMU UNMASKED 0x10000001（bit20 なし）。MASK の読み返し 0x00100000。目印 0xB3000001 を確認、RingPos 1417 → Target 1422（+5）。TrialDone 1、Isrs 1、LastInt0 0x00100000、AfterClear 0、StormTrips 0。**fence 投入から ISR まで 17 us**。
- `WddmTrace` v18：`IsrCalls=1610`、`IsrByMessage=[1610,0,0,0]`、`IsrGpuOurs=1`、`IsrVsyncOurs=1609`、`IsrNeither=0`、`IsrBoth=0`、`IsrMaxUs=69`、`VsyncNotifies=1609`（VSync は従来どおり）。`IsrLastGpu`：FenceSeq 0（最初の W-3 job より前の試し fence）、Int0 0x00100000。
- W-3a は 53/53（Fallback 0、GPU 平均 10.7 us / 最大 33 us）、W-2b は 43/43。TDR なし、System ログに Display / dxgkrnl の事象なし、DWM は同じ pid のまま。
- teardown（flags 0 を確かめてから 2 回目の restart-device）：DisarmStatus 0、Armed 0、KeepCx 0、DOD に戻って dev OK。実行中のスナップショットの DisarmStatus 0xC0000225 は未 disarm の初期値（STATUS_NOT_FOUND）。
- 分かったこと：IRQ 332 の GPU 割り込み（RBBM bit20）は、この adapter の割り込みとして `InterruptRoutine` に届く。GPU と VSync はどちらも MessageNumber 0 で届いた。line 割り込みの MessageNumber は常に 0 なので、同じ線か別の線かはこの値からは決められない。W-3b-1 以降も `EpiGpuIsr` は VSync と合わせて毎フレーム呼ばれる前提で軽く保つ。
- 残り：`PagingError=9`、`VaWalkFail=4` は以前から（W-3b とは無関係）。
- 記録：scratchpad の `irq_v130a.bin`、`irq_v130a_stop.bin`、`trace_v130a.bin`、`fence_v130a.bin`。

W-3b-1 の DXGK 側の実装（v131 の owner 側と合わせて実機で合格。下記）：

- in flight の表は W-3b-1 では 1 件の slot（`epi_w3_worker.inc` の `g_W3bSlot`）。`State` は `Seq` の下位 30 bit と 2 bit の状態（FREE / PENDING / ISR_DONE / WORKER_DONE）を 1 つの LONG にまとめたもの。前の job の割り込みが次の job の slot を取ることはない。
- worker（`EpiW3Fence`）は job を公開する前に、`g_W3Lock` の中で slot に `W`、`SubmissionFenceId`、投入時刻を書き、`State` を PENDING にする。したがって、CP が fence を書くより前に slot が用意されている。
- ISR（`EpiWddmIsrRecord` → `EpiW3bIsr`、`EpiGpuIsr` が TRUE のとき）：slot が PENDING で、`Result.FenceSeq` がその `Seq` 以上なら、CAS で ISR_DONE にする。CAS に勝った場合だけ、ISR の中で `DXGK_INTERRUPT_DMA_COMPLETED`（専用の notify block）を `DxgkCbNotifyInterrupt` に渡し、`DxgkCbQueueDpc` を呼ぶ。`LastDoneFence`、`DmaCompleted`、`W3bIrqFences`、投入から ISR までの時間もここで記録する。slot が PENDING でなく、同じ `Seq` だったものは `W3bIsrDup`、それ以外は `W3bIsrUnknown`（W-3b-0 の試し fence もここに数えられる）。
- DPC（`BASIC_DISPLAY_DRIVER::DpcRoutine` → `EpiWddmDpc` → `EpiW3bDpc`）：slot が ISR_DONE なら、同じ `Seq` の request を mailbox から外し、Status=SUCCESS、FenceSeen=ISR の fence として worker を起こす。owner はこの job の `EpiW3Complete` を呼ばなくてよい。呼んでも無視される。
- worker は待ちが終わったら、CAS で PENDING → WORKER_DONE を試す。ISR が先に勝っていれば、その fence は報告済みとして扱い（`EpiW3Fence` が TRUE を返す）、`EpiWddmRunQueue` は DMA_COMPLETED を 2 回目は送らない。そうでなければ、今までどおり worker が報告する。CAS に負けた後の ISR は報告しない。
- `ResetFromTimeout` / `ResetEngine` は slot を PENDING → WORKER_DONE にし、reset の後に ISR が fence を報告しないようにする。
- 割り込みの来ない owner（W-3a の形）では、slot は毎回 WORKER_DONE で終わる。動きは W-3a と同じ。
- trace：v18 の `W3bIrqFences`、`W3bIsrDup`、`W3bIsrUnknown`、`W3bLastIrqFence`、`W3bInFlightMax`（W-3b-1 では 1）、`W3bSubmitToIrqSumUs` / `MaxUs` を記録する（driver の load の間の累計）。版は 18 のまま。
- 確認：`tools/smmu_test/w3_test.cxx` に 9 ケースを追加した（割り込みなし、ISR → DPC、DPC の遅れ、ISR の後の Complete、古い fence、reset の後の割り込み、ISR の後の owner のエラー、job のない ISR、30 bit の折り返し）。すべてのホスト試験に合格。ARM64 Release build、stack check（PASS、1904 byte）、ISR 配置検査にも合格。

W-3b-1 の owner 側（ユーザー）に必要なこと：

- opt-in の bit を 1 つ足す（案：`EpiGpuProbe2` bit15 = 0x8000、W-3b-0 を前提、全 flags 0xFFFF）。
- W-3 の fence の `CP_EVENT_WRITE` に IRQ ビットを立てる（`70460004 80000004 <IOVA lo> <hi> <Seq32>`）。heartbeat / W-2b / P-2 には立てない。
- 完了を polling で待たない。watchdog だけ残す：fence page の DWORD0 が 100 ms 以内に `Seq` に届かなければ、今までどおり失敗として扱う。止める前に disarm する。
- `EpiW3Complete` は任意（診断用）。ISR の経路で job が先に外されていれば無視される。worker は 1 件ずつ進むので、次の job を `EpiW3Take` で受け取れたなら、前の job は終わっている。

W-3b-1 の owner 側（v131、ユーザー実装。診断 ABI は [W3B1_OWNER.md](W3B1_OWNER.md)）：`EpiGpuProbe2` bit15（`EPI_GMU_PROBE2_W3B1=0x8000`、全 flags 0xFFFF、W-3b-0 が前提）。W-3 の job の packet は `70460004 80000004 70300000 FFFFFFFF <Seq32>`。owner は WPTR を進めたら完了を待たずに loop に戻る。外出し中の job があるときは 10 ms ごとに起きて、100 ms の watchdog（fence page の DWORD0）と ring の drain（100 ms）を見る。成功した job でも `EpiW3Complete` は呼ばない。完了は ISR / DPC の経路だけ。失敗のときは MASK=0 → CLEAR → 同期 disarm の後に失敗の Complete を返す。新しい診断 `EpiDiag/GpuWddmIrqFence`（32 byte）。

v131 の実機結果（2026-11-15、再起動後 1 回、v131a）：**合格。**

- 手順：`EpiGpuProbe2=0xFFFF`（他は v130 と同じ）→ `pnputil /restart-device`。約 50 秒で step 0x2247、WDDM mode 2。flags は自動で 0 に戻った。
- `WddmTrace` v18：`W3Jobs=53`、`W3Good=53`、`W3Fallback=0`、`W3Disabled=0`、**`W3bIrqFences=53`**（すべての fence を ISR が報告）、`W3bIsrDup=0`、`W3bIsrUnknown=1`（W-3b-0 の試し fence）、`W3bLastIrqFence=53`、`W3bInFlightMax=1`。`LastSubmitFence = LastDoneFence = DmaCompleted = 53`、`Resets=0`、`NotifyFail=0`。
- 時間：投入から ISR まで平均 159 us / 最大 376 us（owner の起床と ring への書き込みを含む）。worker の待ちは平均 261 us / 最大 1007 us。owner は polling しないので `GpuUs` は 0。
- ISR：`IsrCalls=3860`（GPU 54、VSync 3806）、`IsrNeither=1`、`IsrBoth=1`、`IsrMaxUs=114`。storm なし。GPU と VSync が同じ割り込みで立った 1 回と、どちらも自分のものと答えなかった 1 回がある。線を共有しているなら起こりうる範囲 [U]。
- `GpuWddmIrqFence`：IrqFences 53、Watchdogs 0、LastSeq 53、FenceSeen 53、Pending 0、DrainTimeouts 0。`GpuWddmIrq`：Isrs 54（試し 1 + job 53）、StormTrips 0。
- W-2b は 43/43。TDR なし、System ログに Display / dxgkrnl の事象なし、DWM は同じ pid のまま。
- teardown（flags 0 を確かめてから 2 回目の restart-device）：DisarmStatus 0、Armed 0、KeepCx 0、IrqFences 57 / Watchdogs 0 / Pending 0、DOD に戻って dev OK。
- 記録：scratchpad の `irq_v131a.bin`、`irqf_v131a.bin`、`trace_v131a.bin`、`fence_v131a.bin`。
- 次：W-3b-2（同時に GPU に置く job を最大 N 件、N 件の mailbox、CPU engine への戻り）。

W-3b-2 の DXGK 側の実装（v132 / v133 の owner 側と合わせて実機で合格。下記）：

- `epi_w3_worker.inc` を書き直した。W-3b-1 の 1 件の slot と、1 件ずつの request（worker の stack 上の `EPI_W3_REQUEST`）は廃止した。代わりに、最大 8 件（`EPI_W3_DEPTH`）の ring `g_W3Ring` と、窓 `[Head, Tail)` を使う。`EPI_W3_JOB`（64 byte）と Open / Take / Complete / Close の名前と形は変えていない。
- worker（`EpiW3Submit`、`EpiWddmRunQueue` から呼ぶ）：CPU で仕事を終えてから、job を `Tail` に置いて公開する（`g_W3Lock` の中で slot を書いてから `Tail` を進める）。owner を起こして、待たずに次の submission に進む。TRUE を返した fence は、この loop では報告しない。ring に空きがなければ、空くまで待つ（DPC、owner の失敗、Close で起きる。1 回 1 秒まで）。
- 退かせ方（retire）：job は必ず `Seq` の順に退く。1 回の retire で退いた中で最も新しい fence を、`DXGK_INTERRUPT_DMA_COMPLETED` で 1 回だけ報告する（それ以前の fence も完了と扱われる）。`Head` を動かすのは ISR と同期した場所だけで、`Tail` を動かすのは worker だけ。ISR は lock なしで窓を読める。
  - ISR：`EpiGpuIsr` の `FenceSeq`（fence page の Seq32）までを退かせる。`Tail` 以上の値（公開していない Seq）は何も退かせない。退いた後の同じ値や古い値は `W3bIsrDup`、それ以外は `W3bIsrUnknown`。
  - owner の `EpiW3Complete`（Status が成功で、FenceSeen == Seq）：その Seq までを、worker の adapter の `DxgkCbSynchronizeExecution` の中で退かせる。polling する owner（W-3a の形）向け。IRQ を使う owner は呼ばなくてよい。
- drain（窓の中を全部まとめて CPU engine で報告する。CPU の仕事は終わっているので常に正しい。`W3Fallback` と `W3bDrainFences` に数える）。行うのは次のとき：
  - owner の失敗（成功でない Status、または FenceSeen != Seq の Complete）。drain した後に W-3 を無効にする（`W3LastBad` に記録）。
  - `EpiW3Close`。無効にはしない。その後の fence は、mailbox が閉じているので CPU engine で報告する。
  - 最も古い job が 1 秒進まないとき（`EpiW3Service`。worker は 1 秒ごとに起きる）。無効にして、`W3LastBad` は Status=STATUS_IO_TIMEOUT にする。同期の中で、その job がまだ最も古いことを確かめてから行う。
  - preemption（DMA_PREEMPTED を報告する前）と、CPU engine での報告の前。in flight の fence より先に、後の fence を報告しないようにするため。
- reset（`ResetFromTimeout` / `ResetEngine`）：窓を報告せずに捨てる（abort）。停止（`EpiW3ForgetAfterStop`）でも捨てて、同期の中で `Seq` を 1 に戻す。
- drain で報告した job を、owner がまだ Take していないことがある（preemption など）。その job は後で Take できる。owner は普段どおり投入してよく、その fence の割り込みは `W3bIsrDup` として無視される。ring の空きは `min(Head, TakeSeq)` から数えるので、Take されていない job は上書きされない。drain の後、ring が Take されていない job で埋まったままなら、owner が止まっていると見なす（無効にする。Status=STATUS_DEVICE_BUSY）。
- 停止の順番の注意：`bdd.cxx` は `EpiWddmStop` の前に `EpiWddmSetIsrInterface(NULL)` を呼ぶ。そのため、retire の同期には `EpiWddmSyncIsr` ではなく、worker の `W->Dxgk` を使う（`EPI_W3_SYNC`）。
- trace：v18 のまま。`W3bInFlightMax`（最大 8）と `W3bDrainFences` が入る。`W3SumUs` / `W3MaxUs` は、投入から退くまでの時間（全経路の合計）。`W3bSubmitToIrqSumUs` / `MaxUs` は、ISR で退いた job の分だけ。
- 確認：`tools/smmu_test/w3_test.cxx` を 17 ケースに書き直した（pipeline、順序どおりの ISR retire と最新の fence だけの報告、Dup / Unknown、polling owner の Complete、誤った fence、owner のエラー、Take していない job への Complete、Close、1 秒の timeout と Expect の確認、ring が満杯で ISR を待つ、満杯のまま進まない、preemption の drain と Take されていない job、owner が止まったとき、reset、adapter がないとき、停止、Seq の 0x7FFFFFFF → 0x80000000）。すべてのホスト試験、ARM64 Release build（警告 0）、stack check（PASS、1904 byte）、ISR の配置検査に合格。
- v131 の owner（1 件ずつ Take する）でも動く。その場合 `W3bInFlightMax` は ring の上では大きくなるが、GPU に同時に置かれるのは 1 件。

W-3b-2 の owner 側（ユーザー）に必要なこと：

- opt-in の bit を 1 つ足す（案：`EpiGpuProbe2` bit16 = 0x10000、W-3b-1 が前提、全 flags 0x1FFFF）。
- 前の job の完了を待たずに `EpiW3Take` を続けて呼び、取れた job を順に ring に置く。DXGK 側は最大 8 件まで出す。`Seq` は 1 ずつ増える（drain の後も飛ばない）。
- watchdog は、GPU に置いた中で最も古い job で判定する。fence page の DWORD0 が 100 ms 以内にその `Seq` に届かなければ失敗とする。
- 失敗のときは、disarm した後に、失敗した job で `EpiW3Complete` を 1 回呼ぶ（Status は失敗の値）。DXGK 側が、GPU に置いたままの job を含めて全部 CPU engine で報告し、W-3 を無効にする。残りの job に Complete を返す必要はない。
- 停止のときは `EpiW3Close` だけでよい。GPU に置いたままの job も、DXGK 側が drain で報告する。
- heartbeat / W-2b / P-2 の packet は、IRQ の job の間に入ってよい（ring は CP の上で直列）。ring の空きは、まだ drain されていない packet の分を空けておくこと。

W-3b-2 の owner 側（v132、ユーザー実装。[W3B2_OWNER.md](W3B2_OWNER.md)）：`EpiGpuProbe2` bit16（`EPI_GMU_PROBE2_W3B2=0x10000`、全 flags 0x1FFFF）。`epi_w3_pipeline.inc` で最大 8 件の job を待たずに続けて投入する。watchdog は最も古い job の投入時刻から 100 ms。ring の空きは RPTR と shadow の小さいほうから数える。失敗のときは disarm の後に Complete を 1 回、停止のときは Close だけ。新しい診断 `EpiDiag/GpuWddmIrqQueue`（52 byte）。

v132 の実機結果（v132a、再起動後 1 回）：**W-3b-2 の前に失敗。** A-1 の自己試験（`Probe2` bit3）のフレーム 160 で、Cp.Reason=16（1 フレームの 100 ms の制限）、STATUS_IO_TIMEOUT、GpuGmuStatus=0xF（E_CP）。CP はフレーム 159 の data[25]=A100009F まで書いていて、RPTR=WPTR=shadow=0x60D（=109+9×160）。INT エラーなし、FSR=0x400 のみ。teardown は安全で KeepCx=0。デバイスは CM_PROB_FAILED_POST_START になり、flags 0 で restart-device して DOD に戻した。原因は未確定（私は当初「241 フレーム全体で 100 ms」と読み違えた。実際の制限はフレームごと）。

A-1 の時間の見直し（v133、ユーザー実装。[A1_TIMING.md](A1_TIMING.md)）：精密な時計（KeQueryInterruptTimePrecise）に替え、完了の確認を timeout の判定より先に行う（owner thread が遅れて起きても、完了していれば成功）。合格の条件は変えていない。新しい診断 `EpiDiag/GpuGmuA1Timing`（36 byte）。

v133 の実機結果（2026-11-15、再起動後 1 回、v133a）：**合格。**

- A-1：241 フレームすべて合格。1 フレームの待ちは最大 411 us（制限 100 ms）、Timeouts 0、全体の時間 7.58 s（16 ms の間隔とレジストリの書き込みを含む）。v132a の失敗は再現しなかった。
- `WddmTrace` v18（teardown の時点）：`W3Jobs=57`、`W3Good=57`、`W3bIrqFences=57`（すべて ISR の経路）、`W3Fallback=0`、`W3bDrainFences=0`、`W3bIsrDup=0`、`W3bIsrUnknown=1`（試し fence）、**`W3bInFlightMax=4`**。`LastSubmitFence = LastDoneFence = 57`、DMA_COMPLETED の通知は 54 回、GPU の割り込みは 54 回（試しを除く）。57 件の fence に対して割り込みが少ないので、1 回の割り込みで複数の job を退かせたことがある。投入から退くまでの時間は平均 289 us / 最大 1184 us。
- `GpuWddmIrqQueue`：MaxInFlight 7（owner が完了を確かめていない job の数）、Watchdogs 0、RingWaits 0、DrainTimeouts 0、MaxRingUsed 5。
- ISR：Calls 6600（GPU 55、VSync 6545）、Neither 0、Both 0、MaxUs 116、storm なし。W-2b は 45/45。TDR なし、System ログに Display / dxgkrnl の事象なし、DWM は同じ pid のまま。
- teardown（flags 0 を確かめてから 2 回目の restart-device）：DisarmStatus 0、Armed 0、KeepCx 0、InFlight 0、DOD に戻って dev OK。
- 限界：`MaxRingUsed=5` なので、CP の ring で読まれずに残っていた packet は、いつも 1 つ分（5 words）だけだった。CP は fence の packet を数 us で読み終える。そのため、ドライバの上では複数件が in flight になったが、CP の ring に 2 つ以上の packet が同時に溜まったことは実機ではまだ確かめていない。CP が時間をかける仕事（render の IB、W-5）で確かめる。
- 記録：scratchpad の `q_v133a.bin`、`a1t_v133a.bin`、`irq_v133a.bin`、`irqf_v133a.bin`、`trace_v133a.bin`、`trace_v133a_stop.bin`、`GpuGmuA1_v132a.bin`。
- W-3b（§9.21.97）はこれで完了。次は W-3c（paging の中身を CP で実行する）。

#### 9.21.98 W-3c の仕様：paging buffer の VIRTUAL_FILL / VIRTUAL_TRANSFER を CP の 2D blit で実行する（DXGK 側は実装済み、owner 側は未実装）

**目的：** いまは paging buffer の中身をすべて worker が CPU で実行している（`EpiWddmRunPaging`）。v133a の 1 回の起動では、VIRTUAL_FILL が 12 件で合計 54 MB、VIRTUAL_TRANSFER が 2 件で 3.8 MB。W-3c では、この 2 種類を CP の 2D blit で実行し、CPU では実行しないようにする。PTE の更新（UPDATE_PAGE_TABLE、CPU_VIRTUAL）、FLUSH_TLB、segment の物理アドレスで指す FILL / TRANSFER、aperture の map / unmap は、今までどおり CPU で行う。

**前提：** v133 の W-3b-2（`EpiGpuProbe2=0x1FFFF`）と、W-2b の root の切り替え（`CP_SMMU_TABLE_UPDATE`。v128 で 45/45、1 回の書き込みも確認）。W-3c の opt-in は別の bit にする（案：bit17 = 0x20000 で FILL、bit18 = 0x40000 で TRANSFER も。名前と値はユーザーが決める）。

**順序：** paging buffer の中の記録は順番に意味がある。たとえば追い出しでは、VA の中身を移した後に、その PTE を書き換える。そこで W-3c では、worker が今までどおり記録を順に処理し、CP に任せる操作に来たら、**その操作が GPU で終わるまで待ってから**次の記録に進む（W-2b と同じ同期の形）。paging buffer の fence（W-3 の job）は、今までどおり buffer の最後の後に出す。W-3c の job を同時に複数置くことは W-3c ではしない。

**段階：**

| 段 | 内容 | 合格の目安 |
|---|---|---|
| W-3c-0 | VIRTUAL_FILL を CP で実行する。完了の後に CPU が各 page の先頭と範囲の最後の DWORD を読み、pattern と一致するか確かめる（確認つき） | すべての fill が CP で行われ、確認の不一致が 0。DWM の表示が今までと同じ |
| W-3c-1 | VIRTUAL_TRANSFER も CP で実行する。確認は、転送元と転送先の page ごとの先頭と最後の DWORD を比べる | すべての transfer が CP で行われ、不一致が 0 |
| W-3c-2 | 確認を減らす（最初と最後の DWORD だけ）。時間を測る | CPU の時間が減り、TDR なし |

**受け渡し（mailbox、W-2b と同じ形）：** `epi_w3c.hxx`（新規、私）。

- `EPI_W3C_JOB`（64 byte）：`ULONG Op`（1 = FILL、2 = COPY）、`ULONG Flags`（0）、`ULONGLONG RootPa`、`ULONGLONG Generation`、`ULONGLONG DstVa`、`ULONGLONG SrcVa`（FILL では 0）、`ULONGLONG Size`（byte）、`ULONG Pattern`（FILL のみ）、`NTSTATUS Status`、`ULONG GpuUs`、`ULONG Reserved`。
- `VOID EpiW3cOpen(ULONG Ops)`（owner が受け付ける Op の bit：1 = FILL、2 = COPY）、`BOOLEAN EpiW3cTake(EPI_W3C_JOB*)`、`VOID EpiW3cComplete(const EPI_W3C_JOB*)`、`VOID EpiW3cClose()`。job を公開した後、worker は `EpiGpuSessionWake()` を呼ぶ。
- worker は完了を**時間の制限なしに**待つ。GPU がまだ root を参照しているかもしれないうちに、worker が root を手放してはいけないから（W-2b と同じ規則）。実行時間の上限（100 ms）は owner が持つ。Close は SMMU の detach の後に呼び、待っている job を STATUS_CANCELLED で返す。

**DXGK 側（私）：**

- CP に任せる条件：opt-in があり、W-3c が無効になっていないこと。そのうえで次をすべて満たす操作だけを CP に任せる。
  - paging の root が segment 0 で、512 byte 境界、36 bit 未満（W-2b と同じ条件）
  - VA が 4 byte 境界で、size が 4 byte の倍数で 4 KB 以上
  - 範囲のすべての page を `EpiVaMap` で引ける
  - TRANSFER では、転送元と転送先の範囲が重ならない
  - 条件に合わないものは、今までどおり CPU で実行する（`W3cCpu` に数える）。
- キャッシュの手入れ（W-2b の `EpiW2Cache` と同じやり方）。VidMem はシステムのページも含めて CPU からは cached で、GPU は一貫性を自動では保てない。
  - job の前：転送元と転送先のすべての page を clean する。
  - 完了の後：転送先のすべての page を invalidate する。
  - 待っている間、worker はその範囲に触らない。
- 確認（W-3c-0 / -1）：invalidate の後に、上の表の DWORD を CPU で読む。
- 失敗のときの扱い：job の Status が失敗、または確認が合わないときは、その操作を CPU で実行し直す。fill も、重ならない copy も、やり直してよい。そのうえで W-3c を無効にして、`W3cLastBad` に記録する。
- trace：`WddmTrace` version 19。v18 の後に次を足す。
  - `W3cJobs`、`W3cGood`、`W3cCpu`、`W3cRedo`、`W3cDisabled`、`W3cVerifyFail`、`W3cKb`
  - `W3cSumUs`、`W3cMaxUs`（公開から完了まで。キャッシュの手入れの時間は `W3cCacheUs`）
  - `W3cLast`、`W3cLastBad`（`EPI_W3C_JOB`）
- ホスト試験：`tools/smmu_test/w3c_test.cxx`。条件の判定、順序、失敗と確認の不一致のときのやり直し、Close、無効化を確かめる。

**owner 側（ユーザー）：**

- job ごとに、`CP_SMMU_TABLE_UPDATE` で `RootPa`（paging の root）に切り替える（W-2b と同じ）。終わったら boot root に戻す。切り替えで、その context の TLB の古い内容が消えるかどうかは Linux の `a6xx_set_pagetable` で確かめる [U]。CPU が直前に PTE を書いているので、消えないと困る。
- 2D blit（§9.21.17 の G-5 と同じ `r2d_*` の系統。Turnip の `copy_buffer` / `tu_CmdFillBuffer` と同じ形）：
  - FILL：R32_UINT。`RB_2D_SRC_SOLID_C0` = Pattern。
  - COPY：block の大きさは 4 byte（VA と size が 4 の倍数のとき）。
  - 1 回の blit は 1 行で、幅は最大 0x4000 block。
  - 先頭の VA は 64 byte に切り下げ、ずれた分は x の座標にする。0x4000 から x を引いた幅ごとに繰り返す。
  - 複数の行を使った速い形にするかどうかはユーザーが決める [U]。
- キャッシュ：blit の前後の CCU / UCHE の扱いは、Turnip の `handle_buffer_unaligned_store`、`tu_flush_for_access`、`tu_emit_cache_flush` で確かめる。
  - 転送先が 64 byte 境界でないか、size が 64 の倍数でないときは、前に CCU を flush して idle を待つ。
  - 完了の前に、CCU の color を flush（PC_CCU_FLUSH_COLOR_TS）してメモリに書き出し、idle を待つ。
  - そのうえで、W-3 と同じ fence page の書き込みで完了を知る（IRQ ビットは任意）。
- 失敗：100 ms 以内に終わらない、SMMU の fault、CP のエラーのときは、Status を失敗にして `EpiW3cComplete` を呼ぶ。GPU が止まっていれば、今までどおり session を止める。
- ring：W-3 の job（W-3b-2 の pipeline）と同じ ring に、直列に置く。W-3c の job の packet が ring に入る前の W-3 の packet は、先に置いてよい。
- 診断：job の数、blit の回数、最大の時間、fault の snapshot。

**範囲外：** render の IB（W-5）、W-3c の job を待たずに複数置くこと、PTE の更新を CP で行うこと（いまは CPU_VIRTUAL）、物理アドレスの FILL / TRANSFER、TDR（W-3d）。

**DXGK 側の実装（2026-11-15、実機試験はまだ）：**

- `src/epinephrine/epi_w3c.hxx`：`EPI_W3C_JOB`（64 byte、上の並び）、`EPI_W3C_OP_FILL`（1）、`EPI_W3C_OP_COPY`（2）。`EpiW3cOpen(Ops)` の `Ops` は、この 2 つの値の OR。
- `src/epinephrine/epi_w3c_worker.inc`（`epi_wddm.cxx` が `EpiRunPteUpdate` の前に include する）：
  - mailbox は W-2b と同じ形（spin lock、worker のスタック上の request と KEVENT）。`EpiW3cComplete` は、Take された job があるときだけ受け付け、owner からは `Status` と `GpuUs` だけを写す。転送先や大きさは worker が自分の写しで確かめる。`Status` が `STATUS_PENDING` のままなら `STATUS_UNSUCCESSFUL` にする。`EpiW3cClose` は、Take されていてもいなくても、待っている job を `STATUS_CANCELLED` で返す。Close の後の Complete は無視する。
  - 判定（`EpiW3cRun`）：Op が Open されていて、W-3c が無効でないこと。そのうえで root が segment 0、0 でない、512 byte 境界、2^36 未満。VA が 0 でなく 4 byte 境界で、範囲の終わりが 2^36 以下。size が 4 の倍数で 4 KB 以上。COPY では転送元も同じ条件で、範囲が重ならない（隣り合うのはよい）。
  - 前処理：転送先のすべての page を `EpiVaMap` で引き、leaf が読み出し専用なら CPU で行う。転送元の page も引く。範囲の中の部分を `EpiW2Cache(..., FALSE)` で clean する。引けない page があれば CPU で行う。clean の途中で止めても害はない。
  - 公開して `EpiGpuSessionWake`、そして時間の制限なしに待つ。
  - 後処理：転送先の、範囲の中の部分を page ごとに invalidate する。失敗のときも、CPU でやり直す前に invalidate する。そのあと、転送先と転送元の page の境目で区切った断片ごとに、先頭と最後の DWORD を pattern または転送元と比べる。W-3c-0 と W-3c-1 の確認を兼ねる。
  - 成功：`W3cGood` と `W3cKb` を数える。`VaFills` / `VaFillKb`（または `VaXfers` / `VaXferKb`）も数え、CPU で行ったときと同じ合計にする。
  - 失敗（Status が失敗、または確認が合わない）：`W3cRedo` を数え、`W3cDisabled=1` にし、最初の 1 件を `W3cLastBad` に残す。そのうえで `EpiRunFillVirtual` / `EpiRunTransferVirtual` でやり直す。確認が合わないときは、`W3cVerifyFail` を数え、Status を `STATUS_DATA_ERROR` にする。
  - `W3cCpu` は、mailbox が一度でも Open された後に、CPU で行った操作の数。Open される前の起動では 0 のまま。
- `EpiWddmRunPaging`：VIRTUAL_FILL と VIRTUAL_TRANSFER は、まず `EpiW3cFill` / `EpiW3cTransfer` を試し、FALSE なら今までどおり CPU で行う。fill の後の `EpiW2Transaction` は変えていない。
- `WddmTrace` v19（1456 byte）：v18 の後に 10 個の ULONG（`W3cJobs`、`W3cGood`、`W3cCpu`、`W3cRedo`、`W3cDisabled`、`W3cVerifyFail`、`W3cKb`、`W3cSumUs`、`W3cMaxUs`、`W3cCacheUs`）と、`W3cLast` / `W3cLastBad`。`decw1.py` は v19 を読める。
- ホスト試験 `tools/smmu_test/w3c_test.cxx`（`build.cmd` に追加、10 件）：
  - Open される前は何も数えない。
  - FILL と COPY の成功。page の途中から始まる範囲で、clean と invalidate がちょうど範囲を覆うこと、job の中身を確かめる。
  - Op が Open されていないとき。
  - 判定に合わない 16 の場合（重なり、穴、読み出し専用、root と VA の条件など）。
  - owner の失敗、確認の不一致（PENDING のまま返したときを含む）、owner が job の中身を書き換えたときの無視。
  - Take の前の Close と後の Close、Take のない Complete。
  - 待っている間に worker が範囲に触らないこと、map と unmap の数が合うことを assert で見る。
  - 検査をわざと壊すと失敗することを確かめた（最後の DWORD、重なり、invalidate）。
- ARM64 Release：警告なし。stack check は 489 個の関数で PASS（最大 1904 byte、`EpiGpuProbeRun`）。IRQ の配置の確認も PASS。owner が `EpiW3cOpen` を呼ぶまでは、今までと同じ動作になる。

## 参照

- 本家 Linux（master）：`drivers/gpu/drm/msm/adreno/{a6xx_gmu.c, a6xx_gmu.xml, a6xx_gpu.c, a6xx_hfi.c, a6xx_hfi.h, a6xx_catalog.c, adreno_gpu.c}`、`drivers/iommu/arm/arm-smmu/{arm-smmu.h, arm-smmu.c}`、`drivers/iommu/io-pgtable-arm.c`、`drivers/clk/qcom/{gpucc-sc7280.c, gcc-sc7280.c}`、`arch/arm64/boot/dts/qcom/{kodiak.dtsi, sm7325-nothing-spacewar.dts}`
- DSDT v33-akat：`\_SB.PEP0.G0MD / G4MD / G5MD`、`\_SB.GPU0._CRS / RESI`
- silicium/opus-session/report_qcdx_gx*.md（特に GX6、GX7、GX8、GX22、GX23）、session-logs/kd_gx_measure_2026-10-31.txt
- goals/.../GPU_STATUS_AND_OPTIONS.md、ANALYSIS_RESULTS.md（Kodiak パックの WDDM スタック）
- Arm System MMU Architecture Specification（SMMUv2）：`CBAR`、`SCTLR`、`TCR2` などの意味
- 事実の確認にだけ使い、コードは取り込んでいない。リポジトリ全体の出典とライセンスは [CREDITS.md](../../CREDITS.md)

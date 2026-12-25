# Akatsuki Project

~~プロプラドライバに殺意が湧いて~~ オープンソースのWindows用Adrenoドライバーを作るプロジェクト  
Akatsuki Ephinephrineって言います、Akatsukiは特に由来無くて、EphinephrineはAdrenoの語源がAdrenalineで国際一般名がEphinephrineだから。かっこいいしね。  

大元はもれがNothing Phone (1)「spacewar」にWin11を移植しようとしたときに苦しみながらGPUドライバを動作させようとしたときのいろいろな情報から。  
現状としては普通にまず動作させることを第一目標としているからまぁバイブコーディングだけど今後としては普通に勉強とかしてちゃんと書きたい。  

なんで寺院に機械があんだよ

教えはどうなってんだ教えは

お前ら禁じられた機械を平気で使ってんじゃねえか

分かってんのか！？

「シン」が生まれたのは人間が機械に甘えたせいだろうが

金取んのかよ！？

くそったれ！

## 開発状況（実機 v152 ＋ M2 Mesa Turnip Vulkan 1.3 達成）

Nothing Phone (1) の内蔵パネルに Windows の画面を表示し、Adreno でテクスチャ描画や GMEM を使った連続描画を実機検証した。一般の Direct3D アプリ向けの GPU アクセラレーションは開発中。

- **実機確認済みの v133a** では、WDDM のフェンス 57 件すべてを GPU 割り込みで完了した。同時処理は最大 4 件で、CPU へのフォールバックは 0 件。[W-3b-2 の仕様](docs/g0/W3B2_OWNER.md)
- **v134** では、ページング時のメモリ初期化（FILL）とコピー（COPY）を GPU に渡す機能を追加した。実機の併用試験で FILL 14 件と COPY 4 件がすべてサンプル検査に合格し、同時処理中のフェンスは最大 8 件に達した。[実機試験の結果](docs/g0/W3C_DEVICE.md)と[W-3c の仕様と診断](docs/g0/W3C_OWNER.md)を参照。

- **v135** で転送範囲の両端だけを検査する試験モードを追加。実機で 18 件を処理したが、PagingError 1 件は未解明。従来の検査も選択できる。
- **v136** でタイムアウト時に GPU の停止を確認して CPU 処理へ戻す経路を追加。実機では通常の CPU 経路を確認した。実際の TDR と GPU の再起動は未検証。[実測値と復旧設計](docs/g0/W3D_RECOVERY.md)
- **v137〜v139** で計画停止と GPU タイムアウト後の CPU 引き継ぎを実機確認。v139 ではフェンス 20 のページングレコード長が 0 になり、8 MiB の FILL も期限超過した。W-3c の安定化と W-3d の復旧試験を継続中。
- **v140** でフェンス 20 の提出範囲に一致する構築履歴を別のバッファで確認。GPU は 8 件成功後に CPU へ引き継ぎ、タイムアウトは再現しなかった。当時はページングエラーが残っていた。[再現条件とログの読み方](docs/g0/W3D_RECOVERY.md#v140)
- **v141** でページングバッファの取り違えを修正。実機で 57 件すべての提出範囲が一致し、PagingError は 0 件。欠けていた 2,532 エントリの更新が戻った。[実装と検証結果](docs/g0/W3D_RECOVERY.md#v141)
- **v142** の再試験で GPU が FILL 14 件と COPY 4 件を全件処理し、ページングエラーは 0 件。初回の SMMU 初期化失敗は未解明。[試験条件と結果](docs/g0/W3D_RECOVERY.md#v142)
- **v143** はサインイン前の実機で GPU 処理 18 件の後も稼働し、11 分の上限で正常停止。生存確認 5,926/5,926 回。追加の FILL/COPY は発生しなかった。[継続試験の結果](docs/g0/W3D_RECOVERY.md#v143)
- **v144〜v145** で SMMU 初期化前レジスタ診断（`GpuSmmuIdSnapshot`）、`epiprobe --stress`、ページテーブル walk キャッシュ＋64 ページバッチマップ（`W3cCacheUs` 54% 短縮）を追加。サインイン後デスクトップ実機で **FILL 70 件・COPY 124 件の計 194/194 件（713,744 KiB ≒ 697 MiB、11,159 blit、割り込みフェンス 295/295 件、リング折り返し 148 回）** をエラー 0 で連続処理し、ユーザーモード往復データ照合（4,096 ページ、エラー 0）と表示専用復帰まで完走した。[負荷試験の結果](docs/g0/W3D_RECOVERY.md#v144v145-実機負荷試験2026-12-25サインイン後デスクトップ)
- **v146（W-4a）** で VidMem（`IOVA 0x80000000`, RO）から UEFI フレームバッファ（`0x72000000` / `PA 0xE1000000`）への **GPU 2D-blit 直接スキャンアウト**（`Probe2=0x47FFFF`）を実装。併せて WoA 持病の BugCheck 0x101 の根本原因（Mu-Silicium UEFI KEP IRM スタブの `x20/x21/x22` 破壊による `DAIF.I` リーク）を特定・修正（`test/v34b-akat-irm-fix` `200bed8`）したうえで、**8 コア全開・サインイン後デスクトップ実機**で **W-4a GPU スキャンアウト 38/38 フレーム（6,042 blit ≒ 394 MB、平均 9.43 ms/フレーム、照合不一致 0、CPU フォールバック 0）** と、同時稼働の **W-3c GPU Paging 594/594 件（2,450,448 KiB ≒ 2.34 GiB、38,295 blit、割り込みフェンス 1,109/1,109 件、2,250,778 PTE 更新、リング折り返し 600 回）＋ ユーザーモード `Lock2`（`delay=0`）204,800 ページ（800 MiB）往復照合** をエラー 0・0x101 0 回で完走し、表示専用モードへ正常復帰した。[W-4a 実機試験の結果](docs/g0/W3D_RECOVERY.md#v146-w-4a-実機試験2026-12-258-コア全開gpu-2d-blit-スキャンアウト)
- **v147〜v148（W-4b）** で MDP `VIG0`（`0x0AE05000`）と Apps SMMU（`0x15000000`）を実機観測し、MDP SID（`0x0900/0x0902/0x0D00/0x0D02`）が `SMR[4]` 経由で **`CB4`（`SCTLR=0xE0`, `M=0` 物理バイパス）** へルーティングされていることを特定。128 MiB 連続 VidMem を 4 GiB 未満（`0xF6B80000`）に優先確保し、`VIG0_SSPP_SRC0_ADDR` + `CTL_0_FLUSH`（`BIT(16)`）で **CPU コピーも GPU blit も不要なハードウェアゼロコピー Flip**（`EpiW4bFlip=1`）を実装した。8 コア全開デスクトップ実機で **16/16 回のゼロコピー Flip（タイムアウト 0、平均 23.55 ms、並列 `Lock2` 32,768 ページ照合エラー 0、表示乱れなし）** と **`0xE1000000` への正常リストア（Apps SMMU `sGFSR=0x00000000`）** を確認した。[W-4b 実機試験の結果](docs/g0/W3D_RECOVERY.md#v147v148-w-4b-実機試験2026-12-25ハードウェア-mdp-vig0-ゼロコピー-flip)
- **v149〜v150（W-5a）** で標準 WDDM 2.0 `D3DKMTSubmitCommand`（`SubmitCommandVirtual`, `!Paging`）からユーザーモードが構築した **Adreno A6xx PM4 IB1** を、プロセス専用 GpuMmu ページテーブル（`CP_SMMU_TABLE_UPDATE` / ASID2）＋ハードウェア保護モード（`CP_SET_PROTECTED_MODE(1)` → `CP_INDIRECT_BUFFER` → `CP_SET_PROTECTED_MODE(0)`）で実行する KMD レンダーエンジン（`EpiGpuProbe2=0x87FFFF`）を実装。併せて VidMem を `MmWriteCombined`（Segment 2 `CacheCoherent=FALSE`）化して ARM64 CPU と Adreno SMMU 間のキャッシュ不整合を解消した。8 コア全開デスクトップ実機で `epiprobe --pm4 8 256`（ユーザーモード PM4 2D-blit FILL 8 本＋COPY 8 本の計 **16/16 IB1・2,496 PM4 DWORD**）を実行し、**平均 203 µs/IB1（最大 577 µs）・1,048,576 DWORD（4 MiB）全件読み戻し一致（エラー 0）・保護違反 0・フォールト 0** で完走、表示専用モードへ正常復帰した。[W-5a 実機試験の結果](docs/g0/W3D_RECOVERY.md#v149v150-w-5a-実機試験2026-12-25ユーザーモード-pm4-ib1-実行)
- **v151（W-5b）** で `epiumd.dll`（WDDM 2.0 UMD、`umd.cfg` `Versions=3`, `GpuRender=1`）に 64 KiB PM4 コマンドバッファ＋モニタードフェンス＋リソース GPU VA マップ＋A6xx 2D-blit PM4 ビルダー（[epi_umd_pm4.hxx](src/epinephrine/umd/epi_umd_pm4.hxx)）を実装し、`ClearRenderTargetView` / `ResourceCopy` / `ResourceCopyRegion` を **`pfnSubmitCommandCb` 経由で Adreno 642L 実機実行** する経路を開通。8 コア全開デスクトップ実機で標準 Direct3D 11 API 試験（`epiprobe --d3d11-gpu 8`、`d3d11.dll` → `epiumd.dll` → `Epinephrine.sys` → Adreno 642L）を実行し、**Clear ×16 ＋ CopySubresourceRegion（128×96）×8 ＋ CopyResource ×8 の計 8 バッチ IB1（37,376 PM4 DWORD、平均 514 µs/フレーム）で全 524,288 ピクセル一致（エラー 0）・保護違反 0**、表示専用モードへの正常復帰まで一発完走した。[W-5b 実機試験の結果](docs/g0/W3D_RECOVERY.md#v151-w-5b-実機試験2026-12-25direct3d-11-umd-gpu-実行)
- **v152（W-6a）** で `epiumd.dll` に最小 3D グラフィックスパイプライン（`umd.cfg` `Gpu3d=1`、4 KiB シェーダー＋頂点ステージング GPU バッファ、`SetRenderTargets` / `SetViewports` / `SetScissorRects` / `IaSetTopology` / `IaSetVertexBuffers` / `Draw`、および実機確認済み A6xx 3D レジスタ＋`ir3` VS/FS `bary.f` PM4 ビルダー）を実装。8 コア全開デスクトップ実機で実 HLSL コンパイル済み DXBC シェーダーを用いる標準 Direct3D 11 3D 試験（`epiprobe --d3d11-tri 4`：`ClearRenderTargetView` → `Draw(3, 0)` → `CopyResource` を 1 本の保護 PM4 IB1 にバッチ投入）を実行し、**Adreno 642L 実機 3D パイプラインによる初の 3D RGB 三角形描画で内部 64,800 ピクセル（`maxErr(B,G,R)=(0,0,0)`）・背景 178,912 ピクセルすべて誤差 0 完全一致**、2D 回帰試験（`--d3d11-gpu 4`、262,144 ピクセル誤差 0）、計 **31/31 IB1 成功（131,098 PM4 DWORD、保護違反 0、HW フォールト 0）**、表示専用復帰まで完走した。[W-6a 実機試験の結果](docs/g0/W3D_RECOVERY.md#v152-w-6a-実機試験2026-12-25direct3d-11-初-3d-三角形描画)
- **M2 / W-6b-1（Mesa Turnip Vulkan 1.3 for Windows ARM64）** で上流 Mesa Turnip（`27.0.0-devel`, `80b500c`）に WDDM 2.3 / `D3DKMT*` 直接バックエンド（[tu_knl_epinephrine.cc](src/turnip/tu_knl_epinephrine.cc)）と Windows ARM64 移植パッチ（[mesa-win-arm64-epinephrine.patch](src/turnip/patches/mesa-win-arm64-epinephrine.patch)、EL0 の `CTR_EL0` / `DC CVAC` トラップ回避を含む）を実装し、LLVM ゼロ・Windows 標準 DLL 3 本のみ依存の ARM64 ネイティブ `vulkan_freedreno.dll`（8.44 MB）をビルド。8 コア全開デスクトップ実機（`Epinephrine.sys` v152）で `glslang` 生成の実 SPIR-V シェーダーを流す独立 Vulkan 1.3 試験（[epivkprobe](tools/epivkprobe/epivkprobe.cpp)）を実行し、**実機上での SPIR-V → NIR → `ir3` コンパイルと Adreno 642L 3D 描画（`sysmem` 2 周＋デフォルト自動 2 周の計 4/4 IB1・最大 174 µs）で、三角形内部 7,200/7,200 ピクセル・背景 56,288/56,288 ピクセルすべてビット完全一致（`maxErr(B,G,R)=(0,0,0)`、保護違反 0、HW フォールト 0、表示専用復帰 OK）** を達成した。[M2 / W-6b-1 実機試験の結果](docs/g0/W3D_RECOVERY.md#m2--w-6b-1-mesa-turnip-vulkan-13-実機試験2026-12-25spir-v--nir--ir3)（[描画結果 PNG](docs/m2/tri_gmem.png)）

## 導入・再インストール・開発を再開するには

1. **実機の導入・再インストール（WoA ＋ Wi-Fi ＋ Akatsuki 一気通貫）**：[導入・再インストール完全ガイド](docs/INSTALL_GUIDE.md) と [プラットフォーム設定マニフェスト](platform/MANIFEST.md) を参照。再インストール時のバックアップ・適用・事前診断（22 項目）は [spacewar-woa `tools/spacewar-kit/`](https://github.com/frost-1256/spacewar-woa/tree/main/tools/spacewar-kit) を使う。
2. [ソースの構成と処理の流れ](src/README.md) で変更箇所を確認する。
3. Visual Studio の x64 開発者コマンドプロンプト（またはマウント済み EWDK）から `tools\smmu_test\build.cmd H`（または `vs`）を実行する。端末を接続せずに SMMU、GMU、W-3、W-3c、W-4a、W-4b、W-5a、W-5b/W-6a UMD PM4（2D＋3D＋`CP_PROTECT` 検査）、割り込みの全 11 スイートをテストできる。
4. ARM64 ドライバのビルドには EWDK を使う（`tools\build_epinephrine.ps1`）。ホストテストだけではドライバ全体のコンパイルや実機での動作は検証できない。

調査記録は [GPU の実験履歴](docs/g0/G0_GPU_SURVEY.md)、[SMMU と GMU の API](docs/g0/G1C_SMMU_GMU_API.md)、[表示専用ドライバの設計](docs/m1/)、[プロジェクトの構想](docs/CONCEPT.md) を参照。

## 設計の要点（M1）

- バインド先は GPU0 を流用し、識別子（ACPI HID）を自作用 `AKAT0001` に差し替える
- 表示専用モデルは Kernel Mode Display-Only Driver (KMDOD) 系
- フレームバッファは SMMU 変換経由の通常メモリ（PTM=1 設計）
- 圧縮 (DSC) はオンを正とし、パラメータは実測で確定したセットを使う
- 電源は Platform Extension Plug-in のデバイス電源モデルへ PoFx で正規登録する。モデルの外からレールを直接叩かない

## プラットフォーム設定

このドライバが依存するプラットフォーム側の設定（DSDT 差分、PEP エントリ等）は [platform/MANIFEST.md](platform/MANIFEST.md) で一覧管理する。プロプライエタリなバイナリ、証明書、パスワード類はこのリポジトリに含めない。

## ライセンス

Epinephrine のために新しく書いたコードは MIT License（[LICENSE](LICENSE)）。

土台の WDK サンプル KMDOD（`src/epinephrine/` のうちサンプル由来のファイルとその改変版）は **Microsoft Public License（MS-PL）** に従う（[src/epinephrine/LICENSE-MSPL.txt](src/epinephrine/LICENSE-MSPL.txt)、出自は [src/epinephrine/UPSTREAM.md](src/epinephrine/UPSTREAM.md)）。リポジトリは MIT と MS-PL の混在になる。

Linux カーネル（GPL-2.0）などは、ハードウェアの事実の確認だけに使い、コードは取り込んでいない。使った資料とデータの一覧は [CREDITS.md](CREDITS.md)。

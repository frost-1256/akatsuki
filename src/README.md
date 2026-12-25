# src

Epinephrine のソースコード置き場。

## GPU と WDDM の構成

各 `.inc` は親の `.cxx` から定義順に読み込む。前のファイルで定義した型や関数を使うため、単独ではコンパイルしない。

| 場所 | 読み始めるところ |
|---|---|
| [epi_gmu.cxx](epinephrine/epi_gmu.cxx) | `EpiGmuBootTest` が起動、試験、終了処理を順に呼ぶ |
| [gmu/](epinephrine/gmu/) | メモリ配置は `memory_plan.inc`、ファームウェア転送は `firmware_copy.inc`、電源は `power.inc`、クロックは `clocks.inc` |
| [probes/](epinephrine/probes/) | コマンド送信や描画の試験。ファイル名の先頭は実験記録の番号に対応する。常駐処理が使う型やデータもある |
| [runtime/](epinephrine/runtime/) | `session.inc` の `GmuRunSession` が応答確認、画面転送、フェンス完了を調整する |
| [epi_wddm.cxx](epinephrine/epi_wddm.cxx) | 共有状態と `EpiWddmDriverEntry` のコールバック登録 |
| [wddm/](epinephrine/wddm/) | 起動と停止は `lifecycle.inc`、メモリ割り当ては `objects.inc`、表示は `display.inc`、画面更新は `scanout_worker.inc` |

### v134 の FILL と COPY を追う

1. [submission.inc](epinephrine/wddm/submission.inc) の `EpiWddmBuildPagingBuffer` が要求を記録する。
2. [queue.inc](epinephrine/wddm/queue.inc) から [paging.inc](epinephrine/wddm/paging.inc) の `EpiWddmRunPaging` に渡る。[epi_w3c_worker.inc](epinephrine/epi_w3c_worker.inc) が GPU に渡せる範囲かを判定する。
3. [epi_w3c.hxx](epinephrine/epi_w3c.hxx) のジョブを [epi_w3c_owner.inc](epinephrine/epi_w3c_owner.inc) が受け取る。GPU が借りたページを参照しなくなるまで、ワーカー側で解放しない。
4. 診断値 `GpuWddmBlit` を生のバイナリとして保存したら、リポジトリ直下で `python tools/read_w3c.py <ファイル名>` を実行する。`jobs` が 0 なら転送は確認できていない。

## ビルドと関連コード

- `epinephrine/`：WDK サンプル KMDOD（microsoft/Windows-driver-samples の video/KMDOD、**MS-PL**）を土台にしたドライバ本体。出自は `epinephrine/UPSTREAM.md`
- ビルド：EWDK の ISO をマウントして `tools/build_epinephrine.ps1`（ARM64 Release、未署名）→ `tools/sign_epinephrine.ps1`（テスト署名）。出力は `build/Release/SampleDisplay/`（Epinephrine.sys、Epinephrine.inf、epinephrine.cat、epiumd.dll）
- 新しく書いたファイル（MIT）：
  - `epi_hw`：表示ブロックの読み取り
  - `epi_panel`：パネル設定（PCFG）の読み込み
  - `epi_edid`：PCFG から EDID を作る
  - `epi_dsi`：DSI でパネルの明るさを変える
  - `epi_vsync`：VSync
  - `epi_gpu`：GPU の試験用 `EpiGpuProbe`
  - `epi_smmu`：adreno SMMU
  - `epi_gmu`：GMU の起動、HFI、GX の電源
- 机上の試験：`tools/smmu_test/`（SMMU／GMU を模擬して動かす）、`tools/edid_test/`（EDID）
- 使った資料とライセンスは [CREDITS.md](../CREDITS.md)
- 構成の計画は [docs/m1/AKATSUKI_M1_PLAN.md](../docs/m1/AKATSUKI_M1_PLAN.md) の WP2 を参照

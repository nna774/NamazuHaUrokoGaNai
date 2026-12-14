# デバイスの震度をヘッダで送るようにした

## 何を決めたか

ファームの`Shindo`が計算したリアルタイム震度の「前回の送信から今までの最大値」を、
`X-Namz-Intensity`ヘッダで毎バッチ送る。ingestはCloudWatchの`DeviceIntensity`
（`DeviceId`次元）へ記録し、apiの`/devices/<id>`は直近1分の最大を
`device_intensity`として返す。ダッシュボードのデバイス詳細ページに行を足した。

## なぜ

[#285のIRAM移設](2026-12-14-shindo-float-in-iram.md)を2号機へOTAで配った後、
「震度の計算が壊れていないか」を確かめる手段がTFTを実機で見ることしか無かった。
デバイスの震度はTFTと速報(`device_prompt`)の判定にしか使っておらず、外へ出るのは
閾値0.5を2秒超えた時だけ。誤報が出ないことで「大きすぎる値を出す壊れ方」は否定
できても、「0に張り付く壊れ方」は次の地震まで分からない。ダッシュボードの概算震度は
ブラウザが生波形から計算した値なので、デバイス側が壊れていても正しく出てしまう。

## 細部の判断

- **送る値は最大値。** 送信は約30秒ごとで、その間に震度は0.25秒ごとに120回ほど
  評価される。平均や最新値より、揺れを取りこぼさない最大値の方が、ベースラインの
  確認にも実際の揺れの記録にも使える。
- **未評価の間はヘッダを空にする。** `Shindo::currentIntensity()`は窓のデータが
  0.3秒分たまるまで0を返す。この0を混ぜると、静置時のベースライン（-1.2〜-0.55）
  よりも大きい値として最大値に勝ってしまうので、`Shindo::hasIntensity()`を足して
  評価前の値を除いた。起動直後の空ヘッダは、ingestが記録しない。
- **Core間の受け渡しは`std::atomic<float>`。** samplingTask(Core1)がCASで最大値を
  更新し、uploaderTask(Core0)が`exchange(NaN)`で読みつつリセットする。
- **devicesテーブルではなくCloudWatch。** 推移を見たいので、heap/backlogと同じ置き場にした。

## 確かめたこと

- `pytest lambda/tests`（216件）、`esp32dev`・`adxl355`・`fake-sensor`・`sensortest`の
  ビルド、`firmware/test/run.sh`。

## 未確認

- 実機からの受信とCloudWatchへの記録、ダッシュボードの表示。ingest/apiのデプロイと
  ファームの配布が要る。

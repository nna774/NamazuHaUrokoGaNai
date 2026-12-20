# 検出限界の目安表（自動生成）

`tools/detection_range.py`で`tools/detection_events.csv`（114件、うちgood=42件）から生成。**このファイルは手で編集せず、事例を追加したらスクリプトを再実行して上書きすること。**

回帰式（verdict=good のみでフィット）: `log10(震源距離[km]) = 1.1071 + 0.2662 * M`

「投げる価値ありレンジ」は回帰予測の0.8〜1.6倍。過去の成功事例の実測/予測比が概ねこの帯に収まることから決めた目安で、統計的に導出した確率ではない。

## 使い方

高度利用者向けEEWが出た地震のうち、上の表で自分のいる震源距離が「投げる価値ありレンジ」に入っていたら[docs/post_hoc_detection.md](post_hoc_detection.md)の手順で確認する。レンジより近い（＝ほぼ確実に捕れている）ものは優先度低、レンジより遠い（＝恐らく埋没）ものは埋没側の実例を増やしたい時だけ拾えばよい。震源距離が分からない時は`python tools/detection_range.py --check <M> <震源距離km>`で判定できる。人間が気づいたものだけに頼らず機械的に洗い出すなら`python tools/scan_quakes.py`（気象庁の公開地震一覧から該当するものを抽出し、`--eew`込みの`detectlab.py`呼び出しまで出す）。

## なぜ「投げる価値ありレンジ」なのか（帯であってシャープな円ではない理由）

物理的には距離減衰で「震度 ∝ M − k・log₁₀(距離)」という形になるので、マグニチュードが大きいほど遠くまで捕れるという傾向自体は妥当。ただしこの回帰はn=42・対数空間の当てはまりも緩く、同じM4.0で震源距離220kmが「微妙」・273kmが「probable」という逆転が実際に起きている（方位・放射パターン、個々の地震の高周波の出方の違い、判定した瞬間の背景ノイズの当たり外れが、M・距離だけでは説明できない分散を生んでいる）。**目安であって保証される検出円ではない。** 事例が増えるほど回帰は締まっていくはずなので、特に境界帯・埋没側の実例を優先して集める価値がある。

## マグニチュード別 投げる価値ありレンジ

| M | 目安距離(震源距離) | 投げる価値ありレンジ |
|---|---|---|
| 3.0 | 80km | 64〜129km |
| 3.5 | 109km | 87〜175km |
| 4.0 | 149km | 119〜238km |
| 4.5 | 202km | 161〜323km |
| 5.0 | 274km | 219〜439km |
| 5.5 | 372km | 298〜596km |
| 6.0 | 506km | 405〜810km |
| 6.5 | 687km | 550〜1100km |
| 7.0 | 934km | 747〜1494km |
| 7.5 | 1269km | 1015〜2030km |

## 学習データ（事例が増えたらここに追記→再生成）

| id | 地震 | 日付 | M | 震源距離 | 判定 | 予測比 |
|---|---|---|---|---|---|---|
| `gunma-kitabu-m3.2` | 群馬県北部 | 2026-08-29 | 3.2 | 44km | warning | 0.48 |
| `nagano-hokubu-m2.2-1623` | 長野県北部 | 2026-12-16 | 2.2 | 49km | warning | 1.00 |
| `nagano-hokubu-m2.3-1154` | 長野県北部 | 2026-12-11 | 2.3 | 50km | critical | 0.96 |
| `joetsu-m2.4-0343` | 新潟県上越地方 | 2026-11-20 | 2.4 | 51km | warning | 0.92 |
| `gunma-hokubu-m3.1-0150` | 群馬県北部 | 2026-12-20 | 3.1 | 51km | good | 0.60 |
| `fukushima-aizu-m3.5` | 福島県会津 | 2026-09-03 | 3.5 | 53km | good | 0.48 |
| `fukushima-aizu-m3.2` | 福島県会津 | 2026-09-10 | 3.2 | 53km | warning | 0.59 |
| `tochigi-hokubu-m2.7-1721` | 栃木県北部 | 2026-09-16 | 2.7 | 54km | critical | 0.81 |
| `tochigi-hokubu-m3.1-0334` | 栃木県北部 | 2026-12-19 | 3.1 | 65km | critical | 0.76 |
| `tochigi-hokubu-m2.9-0440` | 栃木県北部 | 2026-12-19 | 2.9 | 65km | warning | 0.86 |
| `aizu-fukushima-m2.9-1624` | 福島県会津 | 2026-09-28 | 2.9 | 73km | critical | 0.96 |
| `aizu-fukushima-m2.9-0058` | 福島県会津 | 2026-10-01 | 2.9 | 73km | critical | 0.96 |
| `aizu-fukushima-m3.2-0646` | 福島県会津 | 2026-10-26 | 3.2 | 73km | critical | 0.80 |
| `aizu-fukushima-m2.9-0846` | 福島県会津 | 2026-09-25 | 2.9 | 74km | critical | 0.97 |
| `aizu-m3.8-0646` | 福島県会津 | 2026-11-25 | 3.8 | 80km | good | 0.61 |
| `aizu-m3.4-0720` | 福島県会津 | 2026-11-25 | 3.4 | 80km | critical | 0.78 |
| `nagano-hokubu-m2.4-2348` | 長野県北部 | 2026-10-17 | 2.4 | 90km | critical | 1.62 |
| `aizu-m3.2-0532` | 福島県会津 | 2026-11-25 | 3.2 | 101km | critical | 1.11 |
| `toyama-tobu-m2.9` | 富山県東部 | 2026-09-13 | 2.9 | 123km | critical | 1.63 |
| `saitama-nanbu-m3.2-1032` | 埼玉県南部 | 2026-10-01 | 3.2 | 131km | critical | 1.43 |
| `ibaraki-nanbu-m3.2-0230` | 茨城県南部 | 2026-11-08 | 3.2 | 134km | critical | 1.47 |
| `nagano-chubu-m3.9-1414` | 長野県中部 | 2026-11-23 | 3.9 | 136km | warning | 0.97 |
| `nagano-nanbu-m3.7-1440` | 長野県南部 | 2026-12-06 | 3.7 | 136km | critical | 1.10 |
| `ibaraki-nanbu-m3.8-1534` | 茨城県南部 | 2026-09-22 | 3.8 | 139km | good | 1.06 |
| `ibaraki-nanbu-m3.4` | 茨城県南部 | 2026-08-26 | 3.4 | 143km | warning | 1.39 |
| `ibaraki-nanbu-m3.1-0611` | 茨城県南部 | 2026-09-17 | 3.1 | 143km | critical | 1.67 |
| `ibaraki-nanbu-m4.9-0445` | 茨城県南部 | 2026-09-29 | 4.9 | 143km | good | 0.56 |
| `ibaraki-nanbu-m3.9-0601` | 茨城県南部 | 2026-10-02 | 3.9 | 143km | good | 1.02 |
| `ibaraki-nanbu-m3.6-1840` | 茨城県南部 | 2026-12-15 | 3.6 | 143km | critical | 1.23 |
| `noto-m3.8-0011` | 石川県能登地方 | 2026-11-27 | 3.8 | 148km | good | 1.13 |
| `ibaraki-nanbu-m3.5-0941` | 茨城県南部 | 2026-11-18 | 3.5 | 151km | critical | 1.38 |
| `ibaraki-hokubu-m3.9-1910` | 茨城県北部 | 2026-11-30 | 3.9 | 160km | good | 1.14 |
| `ibaraki-hokubu-m3.8` | 茨城県北部 | 2026-08-08 | 3.8 | 161km | good | 1.23 |
| `fukushima-nakadori-m3.3` | 福島県中通り | 2026-08-31 | 3.3 | 163km | critical | 1.68 |
| `ibaraki-nanbu-m4.8` | 茨城県南部 | 2026-09-17 | 4.8 | 163km | good | 0.67 |
| `ibaraki-hokubu-m3.8-1914` | 茨城県北部 | 2026-10-25 | 3.8 | 168km | warning | 1.28 |
| `ibaraki-hokubu-m3.5-0315` | 茨城県北部 | 2026-11-09 | 3.5 | 170km | critical | 1.55 |
| `ibaraki-nanbu-m5.9` | 茨城県南部 | 2026-08-23 | 5.9 | 170km | good | 0.36 |
| `ibaraki-hokubu-m4-0714` | 茨城県北部 | 2026-10-08 | 4.0 | 177km | warning | 1.19 |
| `ibaraki-hokubu-m3.7-0125` | 茨城県北部 | 2026-12-05 | 3.7 | 177km | good | 1.43 |
| `ibaraki-hokubu-m3.6-1446` | 茨城県北部 | 2026-12-17 | 3.6 | 177km | critical | 1.52 |
| `chiba-hokuseibu-m4-1004` | 千葉県北西部 | 2026-10-21 | 4.0 | 184km | good | 1.24 |
| `ibaraki-oki-m3.7` | 茨城県沖(9/6) | 2026-09-06 | 3.7 | 199km | critical | 1.61 |
| `ibaraki-oki-m3.7-0150` | 茨城県沖 | 2026-11-15 | 3.7 | 200km | critical | 1.62 |
| `tama-toubu-m3.9-0451` | 東京都多摩東部 | 2026-12-04 | 3.9 | 203km | critical | 1.45 |
| `fukushima-oki-m4.0-2107` | 福島県沖 | 2026-11-24 | 4.0 | 204km | critical | 1.37 |
| `ibaraki-oki-m3.5` | 茨城県沖 | 2026-08-20 | 3.5 | 206km | warning | 1.88 |
| `gifu-mino-chuseibu-m3.8` | 岐阜県美濃中西部 | 2026-09-10 | 3.8 | 206km | critical | 1.57 |
| `fukushima-oki-m4.1-0922` | 福島県沖 | 2026-10-07 | 4.1 | 211km | warning | 1.34 |
| `ibaraki-oki-m3.9-0615` | 茨城県沖 | 2026-09-19 | 3.9 | 215km | warning | 1.54 |
| `chiba-hokutobu-m5.1` | 千葉県北東部 | 2026-10-01 | 5.1 | 216km | good | 0.74 |
| `chiba-hokutobu-m4.7-1440` | 千葉県北東部 | 2026-11-03 | 4.7 | 216km | good | 0.95 |
| `fukushima-oki-m4.0-2` | 福島県沖(新) | 2026-08-28 | 4.0 | 220km | warning | 1.48 |
| `nihonkai-chubu-m5.0-1837` | 日本海中部 | 2026-11-18 | 5.0 | 222km | good | 0.81 |
| `chiba-hokutobu-m4.8-0413` | 千葉県北東部 | 2026-10-08 | 4.8 | 223km | good | 0.92 |
| `chiba-hokutobu-m5.4-0007` | 千葉県北東部 | 2026-10-29 | 5.4 | 223km | good | 0.64 |
| `chiba-hokutobu-m4.4-0332` | 千葉県北東部 | 2026-10-29 | 4.4 | 223km | good | 1.18 |
| `chiba-hokutobu-m3.9-2227` | 千葉県北東部 | 2026-11-12 | 3.9 | 223km | warning | 1.60 |
| `chiba-hokutobu-m3.5-0419` | 千葉県北東部 | 2026-12-03 | 3.5 | 223km | warning | 2.04 |
| `chiba-hokutobu-m3.7-0434` | 千葉県北東部 | 2026-12-03 | 3.7 | 223km | warning | 1.80 |
| `fukushima-oki-m4.0-3` | 福島県沖(9/4) | 2026-09-04 | 4.0 | 223km | critical | 1.50 |
| `chiba-oki-m4.9` | 千葉県東方沖 | 2026-08-30 | 4.9 | 229km | good | 0.89 |
| `fukui-reihoku-m4.0-1116` | 福井県嶺北 | 2026-12-19 | 4.0 | 229km | critical | 1.54 |
| `chiba-toho-oki-m3.9-0436` | 千葉県東方沖 | 2026-10-08 | 3.9 | 230km | warning | 1.65 |
| `chiba-toho-oki-m4.3-0124` | 千葉県東方沖 | 2026-10-12 | 4.3 | 230km | good | 1.29 |
| `fukushima-oki-m4-0028` | 福島県沖 | 2026-10-28 | 4.0 | 240km | critical | 1.61 |
| `fukushima-oki-m4.6-0925` | 福島県沖 | 2026-10-27 | 4.6 | 250km | good | 1.17 |
| `shizuoka-seibu-m5.7-0104` | 静岡県西部 | 2026-11-08 | 5.7 | 250km | good | 0.59 |
| `fukushima-oki-m4.3-2000` | 福島県沖 | 2026-09-14 | 4.3 | 259km | warning | 1.45 |
| `ibaraki-oki-m4.5-1420` | 茨城県沖 | 2026-11-10 | 4.5 | 260km | good | 1.29 |
| `ibaraki-oki-m5.6-2007` | 茨城県沖 | 2026-11-07 | 5.6 | 262km | good | 0.66 |
| `fukushima-oki-m4.2-0445` | 福島県沖 | 2026-09-19 | 4.2 | 267km | critical | 1.59 |
| `ibaraki-oki-m4.6-1257` | 茨城県沖 | 2026-11-11 | 4.6 | 267km | good | 1.25 |
| `fukushima-oki-m4.3-0305` | 福島県沖 | 2026-11-06 | 4.3 | 268km | warning | 1.50 |
| `ibaraki-oki-m4.5-1401` | 茨城県沖 | 2026-11-09 | 4.5 | 270km | warning | 1.34 |
| `fukushima-oki-m4.5` | 福島県沖 | 2026-08-26 | 4.5 | 271km | warning | 1.34 |
| `fukushima-oki-m4.0-1` | 福島県沖(旧) | 2026-07-24 | 4.0 | 273km | good | 1.84 |
| `fukushima-oki-m4.3-1410` | 福島県沖 | 2026-11-27 | 4.3 | 279km | critical | 1.56 |
| `miyagi-oki-m3.8` | 宮城県沖 | 2026-09-04 | 3.8 | 281km | critical | 2.14 |
| `fukushima-oki-m4.2-1504` | 福島県沖 | 2026-10-25 | 4.2 | 283km | critical | 1.69 |
| `fukushima-oki-m4.5-0730` | 福島県沖 | 2026-09-22 | 4.5 | 299km | critical | 1.48 |
| `fukushima-oki-m4.4-1633` | 福島県沖 | 2026-09-14 | 4.4 | 302km | critical | 1.59 |
| `miyagi-oki-m4.1-0421` | 宮城県沖 | 2026-11-05 | 4.1 | 307km | critical | 1.94 |
| `ibaraki-oki-m5.9-1352` | 茨城県沖 | 2026-11-09 | 5.9 | 313km | good | 0.66 |
| `miyagi-oki-m4.5-0516` | 宮城県沖 | 2026-11-09 | 4.5 | 315km | warning | 1.56 |
| `boso-nanpo-oki-m4.5-1536` | 房総半島南方沖 | 2026-11-10 | 4.5 | 319km | warning | 1.58 |
| `fukushima-oki-m4.7-0053` | 福島県沖 | 2026-12-12 | 4.7 | 319km | good | 1.40 |
| `miyagi-oki-m4.1` | 宮城県沖 | 2026-09-14 | 4.1 | 323km | critical | 2.04 |
| `noto-m5.1-1324` | 石川県能登地方 | 2026-11-16 | 5.1 | 325km | good | 1.12 |
| `miyagi-oki-m4.1-2219` | 宮城県沖 | 2026-10-14 | 4.1 | 331km | critical | 2.10 |
| `miyakejima-oki-m4.3` | 三宅島近海 | 2026-09-13 | 4.3 | 353km | critical | 1.98 |
| `boso-nanpo-oki-m4.9-1909` | 房総半島南方沖 | 2026-11-21 | 4.9 | 357km | good | 1.38 |
| `kanto-toho-oki-m6.1-1939` | 関東東方沖 | 2026-11-06 | 6.1 | 373km | good | 0.69 |
| `hachijo-oki-m5.5` | 八丈島東方沖 | 2026-08-21 | 5.5 | 395km | good | 1.06 |
| `iwate-oki-m4.3-0225` | 岩手県沖 | 2026-10-13 | 4.3 | 436km | critical | 2.44 |
| `sanriku-oki-m6.1` | 三陸沖 | 2026-08-27 | 6.1 | 466km | good | 0.87 |
| `iwate-oki-m5.6` | 岩手県沖 | 2026-08-09 | 5.6 | 471km | good | 1.19 |
| `iwate-oki-m4.3` | 岩手県沖 | 2026-08-28 | 4.3 | 474km | critical | 2.65 |
| `iwate-oki-m5-0107` | 岩手県沖 | 2026-10-24 | 5.0 | 503km | warning | 1.84 |
| `aomori-touhou-oki-m4.6` | 青森県東方沖 | 2026-08-28 | 4.6 | 509km | critical | 2.37 |
| `mie-oki-m6.1-0715` | 三重県南東沖 | 2026-11-01 | 6.1 | 525km | good | 0.98 |
| `aomori-toho-oki-m4.1-0423` | 青森県東方沖 | 2026-10-09 | 4.1 | 532km | critical | 3.37 |
| `aomori-touhou-oki-m4.7` | 青森県東方沖(9/6) | 2026-09-06 | 4.7 | 548km | good | 2.40 |
| `tsugaru-kaikyo-m4.5` | 津軽海峡 | 2026-09-13 | 4.5 | 563km | critical | 2.79 |
| `sanriku-oki-m4.7-1307` | 三陸沖 | 2026-11-12 | 4.7 | 565km | critical | 2.48 |
| `sanriku-oki-m4.5-1933` | 三陸沖 | 2026-11-17 | 4.5 | 587km | critical | 2.91 |
| `urakawa-oki-m6.0` | 浦河沖 | 2026-08-23 | 6.0 | 645km | good | 1.27 |
| `kumamoto-m7.1` | 熊本地震(令和8年) | 2026-07-28 | 7.1 | 869km | good | 0.88 |
| `amakusa-ashikita-m5.7-0222` | 熊本県天草・芦北地方 | 2026-11-19 | 5.7 | 921km | critical | 2.19 |
| `nemuro-m4.2-1539` | 根室半島南東沖 | 2026-11-14 | 4.2 | 927km | critical | 5.52 |
| `ogasawara-seihooki-m7-1110` | 小笠原諸島西方沖 | 2026-10-25 | 7.0 | 1102km | good | 1.18 |
| `ogasawara-seihooki-m5.6-0715` | 小笠原諸島西方沖 | 2026-10-26 | 5.6 | 1126km | good | 2.84 |
| `chichijima-oki-m4.6` | 父島近海 | 2026-09-13 | 4.6 | 1221km | critical | 5.69 |
| `kamchatka-oki-m6.9-1235` | カムチャツカ半島付近 | 2026-10-16 | 6.9 | 2131km | good | 2.43 |


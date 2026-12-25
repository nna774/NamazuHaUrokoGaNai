"""バッチのバイナリ形式のパース。docs/wire_format.md / firmware WireFormat.h と一致。

v1 = ヘッダ + サンプル列。v2 = その後ろに TLV トレイラーが付きうる。
トレイラーは無くても v2 として正しい。
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field

import numpy as np

MAGIC = 0x4E414D5A
HEADER_FMT = "<IBBBBQIIfI"
HEADER_SIZE = struct.calcsize(HEADER_FMT)
MG_TO_GAL = 0.980665

assert HEADER_SIZE == 32, HEADER_SIZE

# --- トレイラー種別（firmware WireFormat.h の TrailerType と一致させる）---
TLV_HEADER_FMT = "<HH"
TLV_HEADER_SIZE = struct.calcsize(TLV_HEADER_FMT)
TRAILER_SENSOR_TEMP = 1
TRAILER_INTENSITY_MAX = 2

# sensor_type（firmware AccelSensor::sensorType() と一致させる）。
# 温度の換算式はチップ依存なので、どのチップかの判定に使う（TLVのtypeとは無関係）。
SENSOR_TYPE_IIS3DHHC = 0
SENSOR_TYPE_ADXL355 = 1
SENSOR_TYPE_LSM6DSO = 2
# 加速度ではない・非校正の生値センサの帯（docs/wire_format.md「sensor_type の帯域」）。
SENSOR_TYPE_PIEZO = 128
# firmware FakeSensor::sensorType()。結合試験用のダミーセンサであることを示す
# sentinel値（実チップの型番と衝突しないuint8_tの最大値）。IIS3DHHCと同じ換算で
# gal相当の値を実際に送るため、非校正センサの帯には含めない（is_calibrated参照）。
SENSOR_TYPE_FAKE = 255

# 表示用の名前。ダッシュボードのデバイス詳細ページで使う。未記録(古いデータ等)と
# 区別するため、FakeSensorも明示的に名前を持たせてある。
SENSOR_TYPE_NAMES = {
    SENSOR_TYPE_IIS3DHHC: "IIS3DHHC",
    SENSOR_TYPE_ADXL355: "ADXL355",
    SENSOR_TYPE_LSM6DSO: "LSM6DSO",
    SENSOR_TYPE_PIEZO: "ピエゾ",
    SENSOR_TYPE_FAKE: "ダミー",
}

# sensor_type の帯域（docs/wire_format.md「sensor_type の帯域」参照）。
# 0〜127: 加速度センサチップ(gal校正対象)。128〜249: 非校正の生値センサ。
# 250〜254: 予約。255: FAKE(結合試験用、gal相当の値を実際に送るため校正対象扱い)。
_SENSOR_TYPE_ACCEL_MAX = 127


def is_calibrated(sensor_type: int) -> bool:
    """detect Lambda等の物理量前提ロジックに、このsensor_typeのバッチを掛けてよいか。

    「128以上なら非校正」という単純な閾値ではない——255(FAKE)は結合試験用に
    gal相当の値を実際に送るセンサなので校正対象として扱う。
    """
    return sensor_type == SENSOR_TYPE_FAKE or sensor_type <= _SENSOR_TYPE_ACCEL_MAX

# ADXL355 の内蔵温度の換算（データシートの公称値）。
#   温度[℃] = 25 + (raw - TEMP_AT_25C) / LSB_PER_DEGC
# 公称値であって校正値ではない。部品ごとのばらつきがあるので**絶対値は当てにならない**。
# ドリフトとの相関を見る用途（相対変化）にのみ使うこと。ファームは生値のまま送る。
#
# 1885 は ADXL355 の値。**1852 は ADXL359 のもので、混同しやすい**
# （ADI のデモコード ADuCM360_demo_adxl355_pmdz は 1852 を使っており誤り）。
# 出典: Linux drivers/iio/accel/adxl355_core.c の adxl35x_chip_info[]。
# ADXL355 = 1885 / ADXL359 = 1852 とチップ別に書き分けられている。
ADXL355_TEMP_AT_25C = 1885.0
ADXL355_TEMP_LSB_PER_DEGC = -9.05


def adxl355_temp_c(raw: int) -> float:
    """ADXL355 の温度生値を℃へ。絶対精度は無い（上のコメント参照）。"""
    return 25.0 + (raw - ADXL355_TEMP_AT_25C) / ADXL355_TEMP_LSB_PER_DEGC


# IIS3DHHC の内蔵温度（データシート DS12292 §7.6, OUT_TEMP_L/H）。
# 実体は12bit値(Temp[11:0])で、16bitの中に**左詰め**（OUT_TEMP_Lの下位4bitは常に0の
# パディング）。TSDr=16 digit/°C、0(12bit値)=25℃基準。よって16bit生値をそのまま
# 使う場合は raw/256 + 25（= 12bit値へ4bit右シフトしてから/16と同じ）。
# 実測でもraw(例: 2816=0x0B00)の下位4bitは常に0で、この左詰め仕様と一致する。
# 公式ドライバ iis3dhhc_from_lsb_to_celsius()（raw/16+25）は12bit値を渡す前提の
# 関数であり、16bit生値のまま渡すと16倍過大に出る（実機投入後に発覚・訂正）。
#
# raw は符号付き16bitだが、ファームはビット列のままuint16として送る
# （firmware/lib/Iis3dhhc/Iis3dhhc.cpp参照）ので、ここで符号拡張してから使う。
def iis3dhhc_temp_c(raw: int) -> float:
    """IIS3DHHC の温度生値(16bit左詰め)を℃へ。"""
    signed = raw - 0x10000 if raw >= 0x8000 else raw
    return signed / 256.0 + 25.0


def temp_c_for(sensor_type: int, raw: int | None) -> float | None:
    """(sensor_type, 生値) から℃へ。換算式が無いセンサ種別や生値が無ければ None。

    `common.device_temp` に記録した DynamoDB アイテムのように、BatchMeta を経由
    しない場所（既に raw/sensor_type だけが手元にある場所）から呼ぶための実体。
    """
    if raw is None:
        return None
    if sensor_type == SENSOR_TYPE_ADXL355:
        return adxl355_temp_c(raw)
    if sensor_type == SENSOR_TYPE_IIS3DHHC:
        return iis3dhhc_temp_c(raw)
    if sensor_type == SENSOR_TYPE_LSM6DSO:
        # 符号付き16bit・256 LSB/℃・0=25℃で IIS3DHHC と同じ式（ST DS12140）。
        return iis3dhhc_temp_c(raw)
    return None


def temp_c(meta: BatchMeta) -> float | None:
    """バッチの温度トレイラーを℃へ。換算式が無いセンサ種別や温度自体が無ければ None。"""
    return temp_c_for(meta.sensor_type, meta.sensor_temp_raw)


@dataclass
class BatchMeta:
    version: int
    sensor_type: int
    sample_format: int
    axes: int
    batch_start_us: int
    sample_rate_hz: float
    sample_count: int
    scale_mg_per_lsb: float
    device_id: int
    # TLV トレイラー。{type: payload}。未知の type もそのまま持つ。
    trailer: dict[int, bytes] = field(default_factory=dict)

    @property
    def sensor_temp_raw(self) -> int | None:
        """センサ内蔵温度の生値（バッチ先頭時点）。無ければ None。"""
        v = self.trailer.get(TRAILER_SENSOR_TEMP)
        return struct.unpack("<H", v)[0] if v and len(v) >= 2 else None

    @property
    def intensity_max_x10(self) -> int | None:
        """バッチの期間にデバイスが評価したリアルタイム震度の最大の10倍。無ければ None。"""
        v = self.trailer.get(TRAILER_INTENSITY_MAX)
        return struct.unpack("<h", v)[0] if v and len(v) >= 2 else None


@dataclass
class Batch:
    meta: BatchMeta
    raw: np.ndarray   # shape (N, axes) int
    gal: np.ndarray   # shape (N, axes) float [gal]（非校正センサでは意味を持たない）

    def timestamps_us(self) -> np.ndarray:
        n = self.meta.sample_count
        dt_us = 1e6 / self.meta.sample_rate_hz
        return self.meta.batch_start_us + np.round(np.arange(n) * dt_us).astype(np.int64)


def parse(data: bytes) -> Batch:
    if len(data) < HEADER_SIZE:
        raise ValueError("too short for header")
    (magic, version, sensor_type, sample_format, axes, start_us,
     rate_mhz, count, scale, device_id) = struct.unpack(HEADER_FMT, data[:HEADER_SIZE])
    if magic != MAGIC:
        raise ValueError(f"bad magic {magic:#x}")
    if axes < 1:
        raise ValueError(f"unexpected axes {axes}")

    meta = BatchMeta(
        version=version, sensor_type=sensor_type, sample_format=sample_format,
        axes=axes, batch_start_us=start_us, sample_rate_hz=rate_mhz / 1000.0,
        sample_count=count, scale_mg_per_lsb=scale, device_id=device_id,
    )

    payload = data[HEADER_SIZE:]
    if sample_format == 0:
        dtype = np.dtype("<i2")
    elif sample_format == 1:
        dtype = np.dtype("<i4")
    else:
        raise ValueError(f"unknown sample_format {sample_format}")

    need = count * axes * dtype.itemsize
    if len(payload) < need:
        raise ValueError(f"payload short: {len(payload)} < {need}")
    raw = np.frombuffer(payload[:need], dtype=dtype).reshape(count, axes).astype(np.int64)
    gal = raw.astype(float) * scale * MG_TO_GAL
    meta.trailer = parse_trailer(payload[need:])
    return Batch(meta=meta, raw=raw, gal=gal)


def parse_trailer(data: bytes) -> dict[int, bytes]:
    """TLV 列を {type: payload} にする。

    壊れていても例外にしない。トレイラーは補助情報であって、これを理由に
    波形1バッチを丸ごと捨てるのは割に合わない。読める分だけ返す。
    """
    out: dict[int, bytes] = {}
    pos = 0
    while pos + TLV_HEADER_SIZE <= len(data):
        typ, length = struct.unpack(TLV_HEADER_FMT, data[pos:pos + TLV_HEADER_SIZE])
        pos += TLV_HEADER_SIZE
        if pos + length > len(data):
            break  # 途中で切れている
        out[typ] = data[pos:pos + length]
        pos += length
    return out

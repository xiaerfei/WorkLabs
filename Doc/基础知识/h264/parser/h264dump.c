// 手写 H.264 解析器（学习用，配合 ../h264.md）
// 第 1 步：按起始码把文件切成一个个 NALU
// 第 2 步：拆 NAL Header（NALU 的第一个字节），认出每个 NALU 是什么
// 第 3 步：删掉载荷里的防竞争字节 03（EBSP → RBSP）
// 第 4 步：比特读取器 u(n)，读出 SPS 开头的 Profile 和 Level
// 第 5 步：ue(v)，接着读 SPS 里长度不固定的字段
// 第 6 步：继续读 SPS，算出画面的宽和高
//
// .h264 文件的格式（AnnexB）：NALU 一个接一个排下去，没有文件头，也没有索引，
// 每个 NALU 前面有一个起始码，用来隔开它们
//
//   +----------+-----+----------+-----+----------+-----+----------+-----+----
//   |start code| SPS |start code| PPS |start code| SEI |start code| IDR | ...
//   +----------+-----+----------+-----+----------+-----+----------+-----+----
//              |NALU1|          |NALU2|          |NALU3|          |NALU4|
//
//   - NALU 自己不带长度，没有起始码就分不清哪里结束、哪里开始
//   - 码流里只有 NALU，没有“帧”这一层；哪几个 NALU 属于同一帧，要靠 AUD 或片头判断
//
// MP4 / FLV 用的是另一种格式（AVCC）：NALU 内容相同，只是把起始码换成了长度。
// 本程序只支持 AnnexB
//
//   +------+-----+------+-----+----
//   |length|NALU1|length|NALU2| ...
//   +------+-----+------+-----+----
//
// 编译：cc -Wall -o h264dump *.c
// 运行：./h264dump t.h264

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "sps.h"

// 从 from 开始找起始码 00 00 01，返回它的位置；找不到就返回 size
//
//   起始码有两种写法，4 字节的里面就包含 3 字节的，所以只找 00 00 01：
//
//      +--+--+--+
//      |00|00|01|      3 字节
//   +--+--+--+--+
//   |00|00|00|01|      4 字节
//   +--+--+--+--+
//      |<------>|      两种都能找到
//
static size_t find_start_code(const uint8_t *data, size_t size, size_t from) {
    for (size_t i = from; i + 3 <= size; i++) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) return i;
    }
    return size;
}

// 把整个文件读进内存，长度写到 *size；失败返回 NULL。用完由调用者 free
static uint8_t *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return NULL; }

    fseek(f, 0, SEEK_END);
    *size = ftell(f);
    rewind(f);

    uint8_t *data = malloc(*size);
    if (!data || fread(data, 1, *size, f) != *size) {
        printf("读取失败：%s\n", path);
        free(data);
        data = NULL;
    }
    fclose(f);
    return data;
}

// nal_unit_type → 名字（文档 3.2 的表，只列常见的）
static const char *nal_type_name(int type) {
    switch (type) {
        case 1:  return "非 IDR 片";
        case 5:  return "IDR 片";
        case 6:  return "SEI";
        case 7:  return "SPS";
        case 8:  return "PPS";
        case 9:  return "AUD";
        default: return "其他";
    }
}

// 删掉防竞争字节：EBSP → RBSP（文档 3.3）
//
//   载荷里如果碰巧出现 00 00 01，会被误认成起始码。所以编码器只要写出了 00 00，
//   而下一个字节 <= 03，就先插一个 03 隔开。解析前要把插进去的 03 删掉。
//   以 SPS 中间的一段为例：
//
//   +--+--+--+--+--+--+--+--+--+--+--+
//   |44|00|00|03|00|04|00|00|03|00|f0|   src（EBSP）
//   +--+--+--+--+--+--+--+--+--+--+--+
//             ^              ^
//             删             删
//   +--+--+--+--+--+--+--+--+--+
//   |44|00|00|00|04|00|00|00|f0|         dst（RBSP）
//   +--+--+--+--+--+--+--+--+--+
//
//   数据里本来就有的 03 不会被误删：
//
//     原始数据      码流（EBSP）
//     00 03         00 03          只有 1 个 00，编码器不插，这里也不删
//     00 00 03      00 00 03 03    删第 1 个 03（插入的），留第 2 个（真数据）
//
//   所以码流里只要出现 00 00 03，这个 03 一定是编码器插的
//
// dst 由调用者准备，至少 size 字节（只删不加，一定装得下）。返回 RBSP 的长度
static size_t ebsp_to_rbsp(const uint8_t *src, size_t size, uint8_t *dst) {
    size_t n = 0;     // dst 已经写了几个字节
    int zeros = 0;    // 刚刚连续读到了几个 00
    for (size_t i = 0; i < size; i++) {
        if (zeros == 2 && src[i] == 0x03) {
            zeros = 0;       // 重新数，这样紧跟着的真数据 03 不会被删
            continue;        // 不拷贝，等于删掉
        }
        zeros = (src[i] == 0) ? zeros + 1 : 0;
        dst[n++] = src[i];
    }
    return n;
}

// 打印一行十六进制，太长就只显示前 32 个字节
static void print_hex(const char *title, const uint8_t *data, size_t size) {
    printf("    %s", title);
    for (size_t i = 0; i < size && i < 32; i++) printf(" %02x", data[i]);
    printf(size > 32 ? " ...\n" : "\n");
}

// 处理一个 SPS：先读，再打印
static void parse_sps(const uint8_t *rbsp, size_t size) {
    SPS sps = {0};
    if (read_sps(rbsp, size, &sps)) {
        print_sps(&sps);
    } else {
        printf("    带自定义量化矩阵，暂不支持\n");
    }
}

// 处理一个 NALU。nal 指向它的第一个字节（起始码之后）
static void parse_nalu(const uint8_t *nal, size_t size, int index) {
    // 第一个字节是 NAL Header（位序按 RFC 的习惯：0 是最高位）
    //
    //   +---------------+
    //   |0|1|2|3|4|5|6|7|
    //   +-+-+-+-+-+-+-+-+
    //   |F|NRI|  Type   |
    //   +---------------+
    //   |0|1 1|0 0 1 1 1|   例：0x67 → F=0  NRI=3  Type=7（SPS）
    //   +---------------+
    //
    // 取 NRI：先右移 5 位挪到最右边，再用 & 只留 2 位
    //
    //   +-+---+---------+
    //   |0|1 1|0 0 1 1 1|   header
    //   +-+---+---+-+---+
    //   |0 0 0 0 0|0|1 1|   header >> 5
    //   +---------+-+---+
    //   |0 0 0 0 0 0|1 1|   & 0x03 → 3
    //   +-----------+---+
    //
    uint8_t header = nal[0];

    // F：禁止位，1 位。正常必须是 0
    //   传输途中发现这个 NALU 坏了，网络设备可以把它改成 1，告诉解码器丢掉它
    int forbidden_zero_bit = header >> 7;

    // NRI：重要程度，2 位，取值 0～3
    //   0    没有别的帧参考它，丢了只影响它自己（如不被参考的 B 帧、SEI、AUD）
    //   非 0 会被参考，或者是参数集，丢了会连累别的帧；数值越大越重要
    //   具体用 1、2 还是 3 由编码器决定，x264 的习惯：SPS / PPS / IDR = 3，I / P = 2
    int nal_ref_idc = (header >> 5) & 0x03;

    // Type：NALU 类型，5 位，取值 0～31。决定后面的载荷按哪种语法去解析
    //   1  非 IDR 片   画面数据：P / B 帧，以及普通 I 帧
    //   5  IDR 片      画面数据：IDR 帧，解码可以从这里开始
    //   6  SEI         附加信息，不影响解码
    //   7  SPS         序列参数集：分辨率、Profile、Level 等
    //   8  PPS         图像参数集：熵编码方式、初始 QP 等
    //   9  AUD         分隔符，标记一帧的开始
    int nal_unit_type = header & 0x1F;

    printf("#%d  长度 %-6zu 头 %02x  F=%d NRI=%d Type=%d  %s\n",
           index, size, header, forbidden_zero_bit, nal_ref_idc, nal_unit_type,
           nal_type_name(nal_unit_type));

    // 头后面的都是载荷
    //
    //   +------+---------------------+
    //   |header|    EBSP（载荷）     |
    //   +------+---------------------+
    //    nal    nal + 1，长 size - 1
    //
    const uint8_t *ebsp = nal + 1;
    size_t ebsp_size = size - 1;

    uint8_t *rbsp = malloc(size);
    if (!rbsp) return;
    size_t rbsp_size = ebsp_to_rbsp(ebsp, ebsp_size, rbsp);

    printf("    删掉 %zu 个 03\n", ebsp_size - rbsp_size);
    print_hex("EBSP", ebsp, ebsp_size);
    print_hex("RBSP", rbsp, rbsp_size);

    // 按类型交给对应的函数去解析
    if (nal_unit_type == 7) parse_sps(rbsp, rbsp_size);

    free(rbsp);
}

// 把码流切成一个个 NALU，每切出一个就交给 parse_nalu
//
//   +--------+-----------------------+--+--------+--------
//   |00 00 01|67 64 00 28 .. 60 c6 58|00|00 00 01|68 eb ..
//   +--------+-----------------------+--+--------+--------
//    ^        ^                       ^  ^
//    start    begin                   end next
//            |<------- NALU -------->|
//
//   end 和 next 之间的 00，是下一个 4 字节起始码（00 00 00 01）多出来的那个 0，
//   不属于这个 NALU，所以 end 要往回退
//
static void split_nalus(const uint8_t *data, size_t size) {
    int index = 0;
    size_t start = find_start_code(data, size, 0);
    while (start < size) {
        size_t begin = start + 3;                            // 跳过 00 00 01
        size_t next  = find_start_code(data, size, begin);   // 下一个起始码
        size_t end   = next;
        while (end > begin && data[end - 1] == 0) end--;     // 去掉尾部的 00

        if (end > begin) parse_nalu(data + begin, end - begin, index++);
        start = next;
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        printf("用法：%s 文件.h264\n", argv[0]);
        return 1;
    }

    size_t size = 0;
    uint8_t *data = read_file(argv[1], &size);
    if (!data) return 1;

    split_nalus(data, size);

    free(data);
    return 0;
}

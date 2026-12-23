#include "sps.h"

#include <stdio.h>

#include "bit_reader.h"

// 这个 Profile 的 SPS 里有没有“色度格式、位深”那一组字段：High 及以上才有
static int has_chroma_info(int profile_idc) {
    switch (profile_idc) {
        case 100: case 110: case 122: case 244: case 44:     // High 系列
        case 83:  case 86:  case 118: case 128:              // 可伸缩 / 多视点扩展，少见
        case 138: case 139: case 134: case 135:
            return 1;
        default:                                             // Baseline、Main 等
            return 0;
    }
}

// 根据读出来的字段算出画面尺寸
static void calc_sps_size(SPS *sps) {
    // 裁剪值的单位不是 1 个像素：4:2:0 的色度宽高都只有亮度的一半，
    // 亮度裁 2 行，色度才正好裁 1 行，所以以 2 为单位
    //
    //              横向    纵向
    //     4:2:0     2       2
    //     4:2:2     2       1
    //     其他      1       1
    //
    int field_factor = sps->frame_mbs_only_flag ? 1 : 2;    // 隔行时纵向再乘 2
    int crop_unit_x = (sps->chroma_format_idc == 1 || sps->chroma_format_idc == 2) ? 2 : 1;
    int crop_unit_y = (sps->chroma_format_idc == 1 ? 2 : 1) * field_factor;

    // 1080p 为例：1080 不是 16 的倍数，编码时补到 68 个宏块 = 1088 行，显示时裁掉 8 行
    //
    //   |<-- 120 x 16 = 1920 -->|
    //   +-----------------------+---
    //   |                       | ^
    //   |                       | |
    //   |         1080          | 68 x 16 = 1088
    //   |                       | |
    //   +-----------------------+ |
    //   |  crop: 4 x 2 = 8      | v
    //   +-----------------------+---
    //
    sps->coded_width  = sps->width_in_mbs * 16;
    sps->coded_height = sps->height_in_map * 16 * field_factor;
    sps->width  = sps->coded_width  - (sps->crop_left + sps->crop_right) * crop_unit_x;
    sps->height = sps->coded_height - (sps->crop_top + sps->crop_bottom) * crop_unit_y;
}

// 读 SPS（文档 4.3），结果放进 *sps，不打印。成功返回 1，遇到不支持的内容返回 0
// 目前读到裁剪参数为止，后面的 VUI 还没读
//
//   前 3 个字节，长度都是固定的：
//
//   +---------------+-----------+---+---------------+----
//   |  profile_idc  |constraint |res|   level_idc   | ...
//   +---------------+-----------+---+---------------+----
//   |0 1 1 0 0 1 0 0|0 0 0 0 0 0|0 0|0 0 1 0 1 0 0 0|        例：64 00 28
//   +---------------+-----------+---+---------------+----
//         100             0       0        40
//
//   第 4 个字节开始，字段长短不一，1 个字节里挤了 6 个：
//
//   +-+-----+-+-+-+-+
//   |1|0 1 0|1|1|0|0|                                        例：ac
//   +-+-----+-+-+-+-+
//    |   |   | | | |
//    |   |   | | | +-- seq_scaling_matrix_present_flag       u(1)  = 0
//    |   |   | | +---- qpprime_y_zero_transform_bypass_flag  u(1)  = 0
//    |   |   | +------ bit_depth_chroma_minus8               ue(v) = 0
//    |   |   +-------- bit_depth_luma_minus8                 ue(v) = 0
//    |   +------------ chroma_format_idc                     ue(v) = 1
//    +---------------- seq_parameter_set_id                  ue(v) = 0
//
//   字段还会跨字节，比如决定宽度的 pic_width_in_mbs_minus1：
//
//           40                78
//   +-----+---------+---------------+
//   |0 1 0|0 0 0 0 0|0 1 1 1 1 0 0 0|                        例：40 78
//   +-----+---------+---------------+
//         |<------- 13 bits ------->|                        ue(v) = 119
//
int read_sps(const uint8_t *rbsp, size_t size, SPS *sps) {
    BitReader br = { rbsp, size, 0 };

    // Profile：用了哪些编码工具，解码器不支持这个 Profile 就解不了
    //   66 Baseline    77 Main    100 High
    sps->profile_idc = read_bits(&br, 8);

    // 6 个约束标志，每个 1 位，表示额外遵守了哪些限制
    //   常见用途：profile_idc = 66 且 set1 = 1，就是 Constrained Baseline（WebRTC 常用）
    sps->constraint_flags = read_bits(&br, 6);

    // 保留位，固定是 0，读掉即可
    read_bits(&br, 2);

    // Level：需要多强的解码能力（分辨率、帧率、码率的上限），值 = Level × 10
    sps->level_idc = read_bits(&br, 8);

    // 这个 SPS 的编号，0～31。PPS 靠它来指明自己用的是哪个 SPS
    sps->seq_parameter_set_id = read_ue(&br);

    sps->chroma_format_idc = 1;    // 没有这个字段时，默认是 4:2:0

    // Baseline / Main 没有下面这一组字段，不能读，否则后面全部错位
    if (has_chroma_info(sps->profile_idc)) {
        // 色度格式：0 只有亮度（黑白）  1 4:2:0（最常见）  2 4:2:2  3 4:4:4
        sps->chroma_format_idc = read_ue(&br);

        // 只有 4:4:4 才有：三个颜色分量是否各自独立编码
        if (sps->chroma_format_idc == 3) read_bits(&br, 1);

        // 位深：每个采样点占几位。存的是“减 8”以后的值，所以 8 bit 存 0，10 bit 存 2
        sps->bit_depth_luma   = read_ue(&br) + 8;    // 亮度
        sps->bit_depth_chroma = read_ue(&br) + 8;    // 色度

        // 是否允许无损编码（QP 为 0 时跳过变换和量化），一般是 0
        sps->qpprime_y_zero_transform_bypass_flag = read_bits(&br, 1);

        // 是否带自定义量化矩阵。0 表示用默认的，一般是 0
        sps->seq_scaling_matrix_present_flag = read_bits(&br, 1);

        // 矩阵的内容还不会读，读不了它，后面的字段就都对不上，只能停在这里
        if (sps->seq_scaling_matrix_present_flag) return 0;
    }

    // 片头里 frame_num（帧号）占几位。存的是“减 4”以后的值
    sps->log2_max_frame_num = read_ue(&br) + 4;

    // POC（显示顺序）的计算方式
    //   0  片头直接写出 POC 的低位（最常见）
    //   1  按固定规律推算，少见
    //   2  显示顺序 = 解码顺序，没有 B 帧时可以用，片头里不用写
    sps->pic_order_cnt_type = read_ue(&br);
    if (sps->pic_order_cnt_type == 0) {
        // 片头里 POC 低位占几位，也是“减 4”以后的值
        sps->log2_max_poc_lsb = read_ue(&br) + 4;
    } else if (sps->pic_order_cnt_type == 1) {
        // 用不到这些值，但必须读掉。其中有几个是 se(v)，它占的位数和 ue(v) 一样，
        // 只是翻译成数字的方式不同，所以跳过时可以用 read_ue
        read_bits(&br, 1);
        read_ue(&br);
        read_ue(&br);
        int count = read_ue(&br);
        for (int i = 0; i < count && i < 255; i++) read_ue(&br);
    }

    // 最多同时保留几帧作参考
    sps->max_num_ref_frames = read_ue(&br);

    // 帧号是否允许跳号，一般是 0
    sps->gaps_in_frame_num_allowed_flag = read_bits(&br, 1);

    // 宽、高：以宏块（16 × 16 像素）为单位，存的是“减 1”以后的值
    sps->width_in_mbs  = read_ue(&br) + 1;
    sps->height_in_map = read_ue(&br) + 1;

    // 1 = 只有逐行帧；0 = 可能有隔行，这时上面的高度只算了一半，要再乘 2
    sps->frame_mbs_only_flag = read_bits(&br, 1);
    if (!sps->frame_mbs_only_flag) read_bits(&br, 1);    // 隔行才有的开关，读掉

    // B 帧 direct 模式怎么推导运动矢量，和宽高无关
    sps->direct_8x8_inference_flag = read_bits(&br, 1);

    // 裁剪：编码只能按 16 的倍数来，多出来的行和列靠它去掉
    int frame_cropping_flag = read_bits(&br, 1);
    if (frame_cropping_flag) {
        sps->crop_left   = read_ue(&br);
        sps->crop_right  = read_ue(&br);
        sps->crop_top    = read_ue(&br);
        sps->crop_bottom = read_ue(&br);
    }

    calc_sps_size(sps);
    return 1;
}

// 打印 SPS，只管显示，不做任何解析
void print_sps(const SPS *sps) {
    printf("    profile_idc = %d\n", sps->profile_idc);
    printf("    constraint_flags = %d\n", sps->constraint_flags);
    printf("    level_idc = %d（Level %d.%d）\n", sps->level_idc, sps->level_idc / 10, sps->level_idc % 10);
    printf("    seq_parameter_set_id = %d\n", sps->seq_parameter_set_id);
    if (has_chroma_info(sps->profile_idc)) {
        printf("    chroma_format_idc = %d\n", sps->chroma_format_idc);
        printf("    bit_depth_luma = %d\n", sps->bit_depth_luma);
        printf("    bit_depth_chroma = %d\n", sps->bit_depth_chroma);
        printf("    qpprime_y_zero_transform_bypass_flag = %d\n", sps->qpprime_y_zero_transform_bypass_flag);
        printf("    seq_scaling_matrix_present_flag = %d\n", sps->seq_scaling_matrix_present_flag);
    }
    printf("    log2_max_frame_num = %d\n", sps->log2_max_frame_num);
    printf("    pic_order_cnt_type = %d\n", sps->pic_order_cnt_type);
    if (sps->pic_order_cnt_type == 0) printf("    log2_max_poc_lsb = %d\n", sps->log2_max_poc_lsb);
    printf("    max_num_ref_frames = %d\n", sps->max_num_ref_frames);
    printf("    gaps_in_frame_num_allowed_flag = %d\n", sps->gaps_in_frame_num_allowed_flag);
    printf("    frame_mbs_only_flag = %d\n", sps->frame_mbs_only_flag);
    printf("    direct_8x8_inference_flag = %d\n", sps->direct_8x8_inference_flag);
    printf("    裁剪：左 %d 右 %d 上 %d 下 %d\n",
           sps->crop_left, sps->crop_right, sps->crop_top, sps->crop_bottom);
    printf("    编码尺寸 %d x %d → 显示尺寸 %d x %d\n",
           sps->coded_width, sps->coded_height, sps->width, sps->height);
}

// SPS（序列参数集）：整个视频的全局配置（文档 4.3）

#ifndef SPS_H
#define SPS_H

#include <stddef.h>
#include <stdint.h>

// 从 SPS 里读出来的内容，按码流里出现的顺序排列。
// 标准里带 minus 的字段（如 xxx_minus4），这里存的都是已经加回去的真实值
typedef struct {
    // ---- 能力要求：解码器先看这几个，判断自己能不能解 ----
    int profile_idc;             // 用了哪些编码工具：66 Baseline，77 Main，100 High
    int constraint_flags;        // 6 个约束标志，表示额外遵守了哪些限制
    int level_idc;               // 需要多强的解码能力，值 = Level x 10，如 40 = Level 4.0

    int seq_parameter_set_id;    // 这个 SPS 的编号，PPS 靠它来引用

    // ---- 颜色格式：只有 High 及以上的 Profile 才有 ----
    int chroma_format_idc;       // 色度格式：0 黑白，1 4:2:0，2 4:2:2，3 4:4:4
    int bit_depth_luma;          // 亮度每个采样点占几位，一般是 8
    int bit_depth_chroma;        // 色度每个采样点占几位，一般是 8
    int qpprime_y_zero_transform_bypass_flag;    // 1 = 允许无损编码，一般是 0
    int seq_scaling_matrix_present_flag;         // 1 = 带自定义量化矩阵，一般是 0

    // ---- 帧号和显示顺序：解析片头时要用 ----
    int log2_max_frame_num;      // 片头里 frame_num（帧号）占几位
    int pic_order_cnt_type;      // POC（显示顺序）的计算方式：0 片头直接写，1 按规律推算，2 等于解码顺序
    int log2_max_poc_lsb;        // 片头里 POC 低位占几位，只有 pic_order_cnt_type = 0 时有

    // ---- 参考帧 ----
    int max_num_ref_frames;                // 最多同时保留几帧作参考
    int gaps_in_frame_num_allowed_flag;    // 1 = 帧号允许跳号，一般是 0

    // ---- 画面尺寸 ----
    int width_in_mbs;            // 宽有几个宏块（1 个宏块 = 16 x 16 像素）
    int height_in_map;           // 高有几个宏块；隔行时只算了一半，要再乘 2
    int frame_mbs_only_flag;     // 1 = 只有逐行帧，0 = 可能有隔行；解析片头时也要用
    int direct_8x8_inference_flag;    // B 帧 direct 模式怎么推导运动矢量，和尺寸无关
    int crop_left;               // 四个方向各裁掉多少，没有裁剪时都是 0
    int crop_right;              // 单位不是像素：4:2:0 时以 2 像素为单位，
    int crop_top;                // 所以 1080p 的 crop_bottom = 4，实际裁 8 行
    int crop_bottom;

    // ---- 下面几个码流里没有，是根据上面的字段算出来的 ----
    int coded_width;             // 编码尺寸，16 的倍数，如 1920 x 1088
    int coded_height;
    int width;                   // 显示尺寸，裁剪以后的，如 1920 x 1080
    int height;
} SPS;

// 读 SPS，结果放进 *sps，不打印。rbsp 是去掉头字节和防竞争字节以后的数据。
// 成功返回 1；带自定义量化矩阵时暂不支持，返回 0
int read_sps(const uint8_t *rbsp, size_t size, SPS *sps);

// 打印 SPS
void print_sps(const SPS *sps);

#endif

// 比特读取器（文档 4.2）

#ifndef BIT_READER_H
#define BIT_READER_H

#include <stddef.h>
#include <stdint.h>

// 比特读取器：记住读到了第几位，每次接着往后读
//
//   SPS 这类数据的字段不按字节对齐，一个字节里可能挤着好几个字段，
//   一个字段也可能跨两个字节，所以要能一位一位地读
//
//          data[0]         data[1]
//   +---------------+---------------+----
//   |0|1|2|3|4|5|6|7|0|1|2|3|4|5|6|7| ...
//   +---------------+---------------+----
//                        ^
//                        pos = 10：前面 10 位已经读过，下一次从这里读
//
typedef struct {
    const uint8_t *data;
    size_t size;    // 一共多少字节
    size_t pos;     // 下一个要读的是第几位（从 0 开始数，单位是位，不是字节）
} BitReader;

// 读 1 位
uint32_t read_bit(BitReader *br);

// u(n)：读 n 位，当作无符号整数（n 最大 32）
uint32_t read_bits(BitReader *br, int n);

// ue(v)：读一个长度不固定的无符号整数（指数哥伦布编码），小数字占的位数少
uint32_t read_ue(BitReader *br);

#endif

/*
 * @FilePath: \epd\main\energy_parse.h
 * @Description: 电费接口的纯字符串解析工具（不依赖 ESP-IDF，可在 PC 上单测）。
 *
 * 服务端返回的是很规整的 XML：<tag>value</tag>，字段名固定，
 * 所以这里不引 XML 解析器，直接按标签名取值，省 flash 也好测。
 */
#ifndef __ENERGY_PARSE_H__
#define __ENERGY_PARSE_H__

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 取 <tag>value</tag> 里的 value（自动去掉首尾空白/换行）。
 * 找不到返回 -1，out 置空串；value 超长时截断。
 */
int ep_xml_get(const char *xml, const char *tag, char *out, size_t out_size);

/*
 * "99.31" -> 9931（单位 0.01 元），按两位小数截断/补零。
 * 解析失败（空串、没有数字）返回 INT32_MIN。
 */
int32_t ep_money_to_centi(const char *text);

/* 9931 -> "99.31"，-5 -> "-0.05" */
void ep_format_centi(char *buf, size_t size, int32_t centi);

#ifdef __cplusplus
}
#endif

#endif /* __ENERGY_PARSE_H__ */

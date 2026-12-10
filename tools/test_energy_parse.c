/*
 * @FilePath: \epd\tools\test_energy_parse.c
 * @Description: main/energy_parse.c 的 PC 端单元测试（gcc，不参与固件）。
 *
 * 编译运行（项目根目录）：
 *   gcc -O2 -Wall -Wextra -I main tools\test_energy_parse.c main\energy_parse.c -o build\test_energy_parse.exe
 *   .\build\test_energy_parse.exe
 */
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "energy_parse.h"

static int failures;

static void check_str(const char *name, const char *got, const char *expect)
{
    if (got == NULL || strcmp(got, expect) != 0) {
        printf("FAIL %-28s got \"%s\" expect \"%s\"\n", name,
               got ? got : "(null)", expect);
        failures++;
    } else {
        printf("PASS %s\n", name);
    }
}

static void check_int(const char *name, long got, long expect)
{
    if (got != expect) {
        printf("FAIL %-28s got %ld expect %ld\n", name, got, expect);
        failures++;
    } else {
        printf("PASS %s\n", name);
    }
}

static void test_xml(void)
{
    /* 与真实接口返回同构，保留换行 / 缩进 */
    static const char *room_xml =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n"
        "<ResultRoomMetersInfo xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\""
        " xmlns=\"https://com.sf.pay.card/\">\r\n"
        "  <resultInfo>\r\n"
        "    <result>1</result>\r\n"
        "    <timeStamp>2026-12-10T13:09:27.4382286+08:00</timeStamp>\r\n"
        "    <msg>成功</msg>\r\n"
        "  </resultInfo>\r\n"
        "  <roomInfo>\r\n"
        "    <RoomNo>00013178</RoomNo>\r\n"
        "    <RoomName>624</RoomName>\r\n"
        "    <RoomAddr>武汉校区学生宿舍.武汉校区4号楼.6楼.624</RoomAddr>\r\n"
        "    <byUserWallet>0</byUserWallet>\r\n"
        "  </roomInfo>\r\n"
        "  <meterList>\r\n"
        "    <MeterInfo>\r\n"
        "      <meterId>1001.012269.1</meterId>\r\n"
        "      <meter_address>112400050153</meter_address>\r\n"
        "      <conType>远传表</conType>\r\n"
        "    </MeterInfo>\r\n"
        "  </meterList>\r\n"
        "</ResultRoomMetersInfo>\r\n";
    static const char *remain_xml =
        "<resultHKRemainPower xmlns=\"https://com.sf.pay.card/\">\r\n"
        "  <resultInfo><result>1</result><msg>成功</msg></resultInfo>\r\n"
        "  <remainPower>\r\n    99.31\r\n  </remainPower>\r\n"
        "  <remainName>元</remainName>\r\n"
        "  <state>电表--在线</state>\r\n"
        "  <valve>分闸</valve>\r\n"
        "  <readTime>2026-12-10 10:22:33</readTime>\r\n"
        "</resultHKRemainPower>\r\n";
    char buf[128];

    check_int("xml result", ep_xml_get(room_xml, "result", buf, sizeof(buf)), 0);
    check_str("xml result value", buf, "1");
    check_int("xml RoomName", ep_xml_get(room_xml, "RoomName", buf, sizeof(buf)), 0);
    check_str("xml RoomName value", buf, "624");
    check_int("xml RoomAddr", ep_xml_get(room_xml, "RoomAddr", buf, sizeof(buf)), 0);
    check_str("xml RoomAddr value", buf, "武汉校区学生宿舍.武汉校区4号楼.6楼.624");
    check_int("xml meterId", ep_xml_get(room_xml, "meterId", buf, sizeof(buf)), 0);
    check_str("xml meterId value", buf, "1001.012269.1");
    check_int("xml meter_address", ep_xml_get(room_xml, "meter_address", buf, sizeof(buf)), 0);
    check_str("xml meter_address value", buf, "112400050153");

    /* 值两侧的空白 / 换行要去掉 */
    check_int("xml trimmed remain", ep_xml_get(remain_xml, "remainPower", buf, sizeof(buf)), 0);
    check_str("xml trimmed remain value", buf, "99.31");
    check_int("xml state", ep_xml_get(remain_xml, "state", buf, sizeof(buf)), 0);
    check_str("xml state value", buf, "电表--在线");
    check_int("xml readTime", ep_xml_get(remain_xml, "readTime", buf, sizeof(buf)), 0);
    check_str("xml readTime value", buf, "2026-12-10 10:22:33");

    /* <result> 不能误匹配到 <resultInfo> / <resultHKRemainPower> */
    check_int("xml missing tag",
              ep_xml_get(remain_xml, "remainPower2", buf, sizeof(buf)), -1);
    check_str("xml missing tag value", buf, "");
    check_int("xml tag boundary",
              ep_xml_get("<resultInfo><result>1</result></resultInfo>", "result",
                         buf, sizeof(buf)), 0);
    check_str("xml tag boundary value", buf, "1");

    /* 超长截断 */
    check_int("xml truncate", ep_xml_get(room_xml, "RoomAddr", buf, 8), 0);
    check_int("xml truncate len", (long)strlen(buf), 7);
}

static void test_money(void)
{
    check_int("money 99.31", ep_money_to_centi("99.31"), 9931);
    check_int("money 99.3", ep_money_to_centi("99.3"), 9930);
    check_int("money 99", ep_money_to_centi("99"), 9900);
    check_int("money 0.00", ep_money_to_centi("0.00"), 0);
    check_int("money -12.5", ep_money_to_centi("-12.5"), -1250);
    check_int("money +7.05", ep_money_to_centi("+7.05"), 705);
    check_int("money spaces", ep_money_to_centi(" 7.05 "), 705);
    check_int("money 1234.56", ep_money_to_centi("1234.56"), 123456);
    check_int("money empty", ep_money_to_centi(""), INT32_MIN);
    check_int("money garbage", ep_money_to_centi("abc"), INT32_MIN);
    check_int("money dot only", ep_money_to_centi("."), INT32_MIN);
}

static void test_format(void)
{
    char buf[24];

    ep_format_centi(buf, sizeof(buf), 9931);
    check_str("format 9931", buf, "99.31");
    ep_format_centi(buf, sizeof(buf), -5);
    check_str("format -5", buf, "-0.05");
    ep_format_centi(buf, sizeof(buf), 0);
    check_str("format 0", buf, "0.00");
    ep_format_centi(buf, sizeof(buf), 100000);
    check_str("format 100000", buf, "1000.00");
}

int main(void)
{
    test_xml();
    test_money();
    test_format();

    if (failures != 0) {
        printf("RESULT FAIL (%d)\n", failures);
        return 1;
    }
    printf("RESULT PASS\n");
    return 0;
}

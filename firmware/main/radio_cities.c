#include "radio.h"
#include <string.h>

static const char *const cities[][2] = {
    {"自动定位", "Auto"}, {"北京", "Beijing"}, {"上海", "Shanghai"}, {"广州", "Guangzhou"},
    {"深圳", "Shenzhen"}, {"长沙", "Changsha"}, {"杭州", "Hangzhou"}, {"成都", "Chengdu"},
};
_Static_assert(sizeof cities / sizeof *cities == RADIO_CITY_COUNT, "Keep city selection in sync");
const char *radio_city_name(unsigned city, bool english) { return cities[city][english]; }

// 沿用 leo-radio 的城市译名，界面与查询共用，避免英文模式显示中文城市菜单。
const char *radio_location_name(const char *name, bool english)
{
    static const struct { const char *english, *chinese; } names[] = {

        {"Beijing", "北京"},       {"Shanghai", "上海"},
        {"Tianjin", "天津"},       {"Chongqing", "重庆"},
        {"Guangzhou", "广州"},     {"Shenzhen", "深圳"},
        {"Dongguan", "东莞"},      {"Foshan", "佛山"},
        {"Zhuhai", "珠海"},        {"Huizhou", "惠州"},
        {"Zhongshan", "中山"},     {"Shantou", "汕头"},
        {"Hangzhou", "杭州"},      {"Ningbo", "宁波"},
        {"Wenzhou", "温州"},       {"Jiaxing", "嘉兴"},
        {"Shaoxing", "绍兴"},      {"Jinhua", "金华"},
        {"Nanjing", "南京"},       {"Suzhou", "苏州"},
        {"Wuxi", "无锡"},          {"Changzhou", "常州"},
        {"Nantong", "南通"},       {"Xuzhou", "徐州"},
        {"Chengdu", "成都"},       {"Mianyang", "绵阳"},
        {"Wuhan", "武汉"},         {"Yichang", "宜昌"},
        {"Changsha", "长沙"},      {"Zhengzhou", "郑州"},
        {"Luoyang", "洛阳"},       {"Jinan", "济南"},
        {"Qingdao", "青岛"},       {"Yantai", "烟台"},
        {"Shenyang", "沈阳"},      {"Dalian", "大连"},
        {"Harbin", "哈尔滨"},      {"Changchun", "长春"},
        {"Shijiazhuang", "石家庄"}, {"Taiyuan", "太原"},
        {"Xi'an", "西安"},         {"Xian", "西安"},
        {"Kunming", "昆明"},       {"Guiyang", "贵阳"},
        {"Nanning", "南宁"},       {"Haikou", "海口"},
        {"Fuzhou", "福州"},        {"Xiamen", "厦门"},
        {"Nanchang", "南昌"},      {"Hefei", "合肥"},
        {"Lanzhou", "兰州"},       {"Urumqi", "乌鲁木齐"},
        {"Hohhot", "呼和浩特"},    {"Yinchuan", "银川"},
        {"Xining", "西宁"},        {"Lhasa", "拉萨"},
        {"National stations", "全国电台"},
    };
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i)
        if (!strcmp(name, names[i].english) || !strcmp(name, names[i].chinese))
            return english ? names[i].english : names[i].chinese;
    return name;
}

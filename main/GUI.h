/*
 * @Author: 'foxbrokenleaf' '2353919304@qq.com'
 * @Date: 2026-10-19 20:12:05
 * @LastEditors: 'foxbrokenleaf' '2353919304@qq.com'
 * @LastEditTime: 2026-11-26 21:40:00
 * @FilePath: \epd\main\GUI.h
 * @Description: 界面（GUI）对外接口。
 *               页面在 GUI.c 里实现：0=当前课程, 1=时钟, 2=日历, 3=清单, 4=电费，
 *               用 layout_no 选页，改 GUI_LAYOUT_COUNT 即可增删页面。
 */
#ifndef __GUI_H__
#define __GUI_H__

#include <stdint.h>

/* 各界面在 layout_no 里的编号（网页保存后也会直接跳到对应页面） */
#define GUI_LAYOUT_TIMETABLE    0       /* 当前 / 下一节课程（NVS 课程表） */
#define GUI_LAYOUT_CLOCK        1
#define GUI_LAYOUT_CALENDAR     2
#define GUI_LAYOUT_CHECKLIST    3
#define GUI_LAYOUT_ENERGY       4       /* 电费：表内剩余 + 余额曲线 */

/* 界面总数：底部页码点、按键翻页都会跟着这个宏走 */
#define GUI_LAYOUT_COUNT        5

/* 当前显示的界面编号（0 ~ GUI_LAYOUT_COUNT-1） */
extern uint8_t layout_no;

/* 创建界面互斥锁：多个任务（按键 / 网页 / 电费后台）都可能刷屏，
 * 上电时调一次即可，不调也不会死（内部会懒创建） */
void Gui_Init(void);

/* 按 layout_no 重绘整个屏幕（内部加锁，可多任务调用） */
void GuiUpdate(void);

/* 手动独占屏幕：调试页要直接操作 EPD 时用，避免和 GuiUpdate 抢显存/总线。
 * 递归锁，可以在持有期间再调 GuiUpdate()。 */
void Gui_Lock(void);
void Gui_Unlock(void);

/* 各界面（GUI.c 内部使用，也允许外部单独调用） */
void ClockGUI(void);
void CalendarGUI(void);
void ListGUI(void);

/* 电费页：表内剩余 + 最近 24 小时余额曲线 */
void EnergyGUI(void);

/* 课程页：按 RTC 时间显示正在上或今天下一节课程 */
void TimetableGUI(void);

#endif /* __GUI_H__ */

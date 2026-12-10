#include "order_system.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* 把订单数组清零，避免后面的 free 或扩容碰到野指针。 */
void order_list_init(OrderList *list) {
    list->items = NULL;
    list->size = 0;
    list->capacity = 0;
}

/* 释放动态订单数组，再恢复成空数组，防止重复释放。 */
void order_list_free(OrderList *list) {
    free(list->items);
    order_list_init(list);
}

/* 数组满了就把容量翻倍，再把订单放到末尾；内存不足时不破坏原数组。 */
int order_list_append(OrderList *list, const Order *order) {
    if (list->size == list->capacity) {
        size_t new_capacity = list->capacity == 0 ? 16 : list->capacity * 2;
        Order *new_items = realloc(list->items, new_capacity * sizeof(Order));
        if (new_items == NULL) {
            return 0;
        }
        list->items = new_items;
        list->capacity = new_capacity;
    }
    list->items[list->size++] = *order;
    return 1;
}

/* 删除一个订单后把后面整体前移，数组中不会留下空洞。 */
int order_list_remove(OrderList *list, size_t index) {
    if (index >= list->size) {
        return 0;
    }
    if (index + 1 < list->size) {
        memmove(&list->items[index], &list->items[index + 1],
                (list->size - index - 1) * sizeof(Order));
    }
    list->size--;
    return 1;
}

/* 顺序扫描单号，文件去重和投件去重都使用它。 */
int order_list_find_id(const OrderList *list, const char *id) {
    size_t i;
    for (i = 0; i < list->size; ++i) {
        if (strcmp(list->items[i].id, id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* 找到占用某个柜号的订单，找不到就说明该柜号当前可存。 */
int order_list_find_cabinet(const OrderList *list, int cabinet) {
    size_t i;
    for (i = 0; i < list->size; ++i) {
        if (list->items[i].cabinet == cabinet) {
            return (int)i;
        }
    }
    return -1;
}

/* 找到相同截止时间的订单，存在重复就直接返回其下标。 */
int order_list_find_deadline(const OrderList *list, int deadline) {
    size_t i;
    for (i = 0; i < list->size; ++i) {
        if (list->items[i].deadline == deadline) {
            return (int)i;
        }
    }
    return -1;
}

/* 扫描全部订单找最小 HHMM，这个下标对应的包裹就是唯一允许取出的包裹。 */
size_t order_list_most_urgent(const OrderList *list) {
    size_t i;
    size_t best = list->size;
    for (i = 0; i < list->size; ++i) {
        if (best == list->size || list->items[i].deadline < list->items[best].deadline) {
            best = i;
        }
    }
    return best;
}

/* 只做基础合法性检查：单号非空、柜号不越界、小时 0～23、分钟 0～59。 */
int order_is_valid(const Order *order, char *error, size_t error_size) {
    int hour = order->deadline / TIME_BASE;
    int minute = order->deadline % TIME_BASE;

    if (order->id[0] == '\0') {
        snprintf(error, error_size, "单号不能为空");
        return 0;
    }
    if (order->cabinet < 0 || order->cabinet >= CABINET_COUNT) {
        snprintf(error, error_size, "柜号必须是 0～25 的整数");
        return 0;
    }
    if (order->deadline < 0 || hour < 0 || hour >= HOURS_PER_DAY ||
        minute < 0 || minute >= MINUTES_PER_HOUR) {
        snprintf(error, error_size, "时间必须是合法 HHMM：小时 00～23，分钟 00～59");
        return 0;
    }
    return 1;
}

/* 用标准 time/localtime 读本机时间；单线程程序直接复制返回的 tm 即可。 */
static int system_local_tm(struct tm *result) {
    time_t now = time(NULL);
    struct tm *local;
    if (now == (time_t)-1) {
        return 0;
    }
    local = localtime(&now);
    if (local == NULL) {
        return 0;
    }
    *result = *local;
    return 1;
}

/* 把本机小时和分钟拼成 HHMM，例如 9 点 5 分得到 905。 */
int system_now_hhmm(void) {
    struct tm local;
    if (!system_local_tm(&local)) {
        return -1;
    }
    return local.tm_hour * TIME_BASE + local.tm_min;
}

/* 输出带秒的完整本机时间，日志和菜单里的时间显示共用这一份格式。 */
int system_format_now(char *buffer, size_t buffer_size) {
    struct tm local;
    if (!system_local_tm(&local)) {
        return 0;
    }
    return strftime(buffer, buffer_size, "%Y-%m-%d %H:%M:%S", &local) > 0;
}

/* 相同分钟仍允许取出，只有严格早于本机当前 HHMM 才算过期。 */
int order_time_not_expired(int deadline, char *error, size_t error_size) {
    int now = system_now_hhmm();
    if (now < 0) {
        snprintf(error, error_size, "无法读取本机时间");
        return 0;
    }
    if (deadline < now) {
        snprintf(error, error_size,
                 "截止时间 %02d:%02d 已早于本机时间 %02d:%02d",
                 deadline / TIME_BASE, deadline % TIME_BASE,
                 now / TIME_BASE, now % TIME_BASE);
        return 0;
    }
    return 1;
}

/* 普通显示只给单号和截止时间，柜号仅查询和投件功能可以显示。 */
void order_print(const Order *order) {
    printf("%-16s %02d:%02d\n", order->id,
           order->deadline / TIME_BASE, order->deadline % TIME_BASE);
}

/* 去掉一行首尾的空格、制表符和换行，让“HT1001, 930, 5”也能解析。 */
static char *trim(char *text) {
    char *end;
    while (isspace((unsigned char)*text)) {
        text++;
    }
    if (*text == '\0') {
        return text;
    }
    end = text + strlen(text) - 1;
    while (end > text && isspace((unsigned char)*end)) {
        *end-- = '\0';
    }
    return text;
}

/* 把一整行按英文逗号拆成三项，并安全地把后两项转成整数。 */
static int parse_line(char *line, Order *order, char *error, size_t error_size) {
    char *id = strtok(line, ",");
    char *deadline = strtok(NULL, ",");
    char *cabinet = strtok(NULL, ",");
    char *extra = strtok(NULL, ",");
    char *endptr;
    long value;

    if (id == NULL || deadline == NULL || cabinet == NULL || extra != NULL) {
        snprintf(error, error_size, "格式应为：单号,截止时间,柜号");
        return 0;
    }
    id = trim(id);
    deadline = trim(deadline);
    cabinet = trim(cabinet);
    if (*id == '\0' || *deadline == '\0' || *cabinet == '\0') {
        snprintf(error, error_size, "三个字段都不能为空");
        return 0;
    }
    if (strlen(id) >= ORDER_ID_LEN) {
        snprintf(error, error_size, "单号长度不能超过 %d 个字符", ORDER_ID_LEN - 1);
        return 0;
    }

    errno = 0;
    value = strtol(deadline, &endptr, 10);
    if (errno != 0 || value > INT_MAX || value < INT_MIN || *trim(endptr) != '\0') {
        snprintf(error, error_size, "截止时间必须是 int 范围内的整数");
        return 0;
    }
    order->deadline = (int)value;

    errno = 0;
    value = strtol(cabinet, &endptr, 10);
    if (errno != 0 || value > INT_MAX || value < INT_MIN || *trim(endptr) != '\0') {
        snprintf(error, error_size, "柜号必须是 int 范围内的整数");
        return 0;
    }
    order->cabinet = (int)value;
    strcpy(order->id, id);
    return order_is_valid(order, error, error_size);
}

/* 逐行读取文件；任何非法行都会指出行号并拒绝整份数据，避免带病运行。 */
int storage_load_orders(const char *filename, OrderList *list,
                        char *error, size_t error_size) {
    FILE *file = fopen(filename, "r");
    char line[INPUT_LINE_LEN];
    int line_number = 0;

    if (file == NULL) {
        snprintf(error, error_size, "无法打开数据文件：%s", filename);
        return 0;
    }

    while (fgets(line, sizeof(line), file) != NULL) {
        Order order;
        char *content;
        char detail[ERROR_MSG_LEN];
        line_number++;

        if (strchr(line, '\n') == NULL && !feof(file)) {
            snprintf(error, error_size, "第 %d 行过长", line_number);
            goto fail;
        }
        content = trim(line);
        if (*content == '\0') {
            continue;
        }
        if (!parse_line(content, &order, error, error_size)) {
            snprintf(detail, sizeof(detail), "%s", error);
            snprintf(error, error_size, "第 %d 行：%s", line_number, detail);
            goto fail;
        }
        if (!order_time_not_expired(order.deadline, error, error_size)) {
            snprintf(detail, sizeof(detail), "%s", error);
            snprintf(error, error_size, "第 %d 行，单号 %s：%s",
                     line_number, order.id, detail);
            goto fail;
        }
        if (order_list_find_id(list, order.id) >= 0) {
            snprintf(error, error_size, "第 %d 行：单号 %s 重复", line_number, order.id);
            goto fail;
        }
        if (order_list_find_deadline(list, order.deadline) >= 0) {
            snprintf(error, error_size, "第 %d 行：单号 %s 的截止时间与其他包裹重复",
                     line_number, order.id);
            goto fail;
        }
        if (order_list_find_cabinet(list, order.cabinet) >= 0) {
            snprintf(error, error_size, "第 %d 行：柜号 %d 已被占用",
                     line_number, order.cabinet);
            goto fail;
        }
        if (!order_list_append(list, &order)) {
            snprintf(error, error_size, "内存不足，读取失败");
            goto fail;
        }
    }
    fclose(file);
    return 1;

fail:
    fclose(file);
    order_list_free(list);
    return 0;
}


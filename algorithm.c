#include "order_system.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 按单号取订单地址；分组只存单号，真正的时间仍从订单库里读取。 */
static const Order *find_order(const OrderList *list, const char *id) {
    int index = order_list_find_id(list, id);
    return index >= 0 ? &list->items[index] : NULL;
}

/*
 * 把 HHMM 转成“当天第几分钟”。
 * 例如 08:30 变成 8 * 60 + 30 = 510。
 * 返回 0 表示这个 HHMM 本身非法，桶排序不能继续使用它。
 */
static int deadline_to_minutes(int deadline, int *minutes) {
    int hour = deadline / TIME_BASE;
    int minute = deadline % TIME_BASE;
    if (deadline < 0 || hour < 0 || hour >= HOURS_PER_DAY ||
        minute < 0 || minute >= MINUTES_PER_HOUR) {
        return 0;
    }
    *minutes = hour * MINUTES_PER_HOUR + minute;
    return 1;
}

/*
 * 小数据使用稳定插入排序。
 * 只有前一个订单严格更晚才向后移动，所以截止时间相同也不会交换原顺序。
 */
static void sorting_insertion_orders(Order *items, size_t size) {
    size_t i;
    for (i = 1; i < size; ++i) {
        Order key = items[i];
        size_t j = i;
        while (j > 0 && items[j - 1].deadline > key.deadline) {
            items[j] = items[j - 1];
            j--;
        }
        items[j] = key;
    }
}

/*
 * 大数据使用分钟桶排序。
 * 合法 HHMM 一共只有 0～1439 个分钟位置，所以每个订单能直接找到自己的桶。
 * 函数先统计每桶数量，再把数量变成写入位置，最后按原数组顺序放入临时数组。
 * 这样既接近线性时间，又能保持相同时间订单的先后顺序。
 */
static int sorting_bucket_orders(Order *items, size_t size) {
    size_t counts[MINUTES_PER_DAY] = {0};
    Order *temp;
    size_t i;
    size_t minute;
    size_t sum = 0;

    for (i = 0; i < size; ++i) {
        int value;
        if (!deadline_to_minutes(items[i].deadline, &value)) {
            return 0;
        }
        counts[value]++;
    }

    /* 把“每桶几个”变成“这个桶从哪个下标开始写”。 */
    for (minute = 0; minute < MINUTES_PER_DAY; ++minute) {
        size_t count = counts[minute];
        counts[minute] = sum;
        sum += count;
    }

    temp = malloc(size * sizeof(Order));
    if (temp == NULL) {
        return 0;
    }
    for (i = 0; i < size; ++i) {
        int value = 0;
        deadline_to_minutes(items[i].deadline, &value);
        temp[counts[value]++] = items[i];
    }
    memcpy(items, temp, size * sizeof(Order));
    free(temp);
    return 1;
}

/*
 * 对外统一排序入口。
 * 小包用插入排序，避免为一两个包裹准备一千四百四十个桶。
 * 大包用分钟桶排序，利用 HHMM 范围固定的特点减少两两比较。
 * 没有归并兜底：非法时间直接返回 0，由上游校验负责拦住。
 */
int sorting_orders_by_deadline(Order *items, size_t size) {
    if (size < 2) {
        return 1;
    }
    if (size <= SORT_INSERTION_THRESHOLD) {
        sorting_insertion_orders(items, size);
        return 1;
    }
    return sorting_bucket_orders(items, size);
}

/* 复制并排序订单，原数组下标不变，哈希表里的下标也就不会失效。 */
static Order *sorted_copy(const OrderList *list) {
    Order *copy;
    if (list->size == 0) {
        return NULL;
    }
    copy = malloc(list->size * sizeof(Order));
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, list->items, list->size * sizeof(Order));
    if (!sorting_orders_by_deadline(copy, list->size)) {
        free(copy);
        return NULL;
    }
    return copy;
}

/* 显示全部订单的单号和时间，只把全局最早的一单标为“当前可取”。 */
void sorting_print_all(const OrderList *list) {
    Order *copy;
    size_t i;
    size_t urgent = order_list_most_urgent(list);
    if (list->size == 0) {
        printf("当前没有订单。\n");
        return;
    }
    copy = sorted_copy(list);
    if (copy == NULL) {
        printf("排序失败：订单时间或内存状态异常。\n");
        return;
    }
    printf("\n单号              截止时间    状态\n");
    printf("----------------------------------------\n");
    for (i = 0; i < list->size; ++i) {
        printf("%-16s %02d:%02d      %s\n", copy[i].id,
               copy[i].deadline / TIME_BASE, copy[i].deadline % TIME_BASE,
               strcmp(copy[i].id, list->items[urgent].id) == 0 ? "当前可取" : "等待");
    }
    free(copy);
}

/* 旧版最急五单函数保留，不显示柜号；新版菜单使用下面的 group_print。 */
void sorting_print_top5(const OrderList *list) {
    Order *copy;
    size_t i;
    size_t count = list->size < GROUP_SIZE ? list->size : GROUP_SIZE;
    if (count == 0) {
        printf("当前没有订单。\n");
        return;
    }
    copy = sorted_copy(list);
    if (copy == NULL) {
        printf("排序失败，无法显示最急订单。\n");
        return;
    }
    printf("\n最急的 %zu 单（旧版函数，只显示单号）：\n", count);
    for (i = 0; i < count; ++i) {
        printf("%s\n", copy[i].id);
    }
    free(copy);
}

/* 初始化主组和追加栏，追加栏还没有申请内存。 */
void group_init(GroupState *group) {
    group->count = 0;
    group->extra_ids = NULL;
    group->extra_count = 0;
    group->extra_capacity = 0;
}

/* 释放追加栏并恢复空组，防止程序退出时泄漏动态内存。 */
void group_free(GroupState *group) {
    free(group->extra_ids);
    group_init(group);
}

/* 只有主组和追加栏都空才调库，否则直接返回，绝不跨过追加栏。 */
int group_load_next(GroupState *group, const OrderList *list) {
    Order *copy;
    size_t i;
    size_t count;
    if (group->count != 0 || group->extra_count != 0) {
        return 1;
    }
    if (list->size == 0) {
        return 1;
    }
    copy = sorted_copy(list);
    if (copy == NULL) {
        return 0;
    }
    count = list->size < GROUP_SIZE ? list->size : GROUP_SIZE;
    for (i = 0; i < count; ++i) {
        strcpy(group->ids[i], copy[i].id);
    }
    group->count = count;
    free(copy);
    return 1;
}

/* 打印一个分组成员，并用全局最早单号判断它是不是唯一可取件。 */
static void group_print_one(const OrderList *list, const char *id,
                            size_t urgent, const char *area) {
    const Order *order = find_order(list, id);
    if (order == NULL) {
        return;
    }
    printf("%-10s %-16s %02d:%02d      %s\n", area, order->id,
           order->deadline / TIME_BASE, order->deadline % TIME_BASE,
           order == &list->items[urgent] ? "当前可取" : "等待");
}

/* 显示主组和追加栏；两者都空时才调下一组，并明确输出调组报备。 */
int group_print(GroupState *group, const OrderList *list) {
    size_t i;
    size_t urgent;
    if (group->count == 0 && group->extra_count == 0) {
        if (!group_load_next(group, list)) {
            printf("排序失败或内存不足，无法调入下一组。\n");
            return 0;
        }
        if (group->count > 0) {
            printf("特殊报备：上一显示组和追加栏均已空，已调入下一组。\n");
        }
    }
    if (group->count == 0 && group->extra_count == 0) {
        printf("当前没有包裹，没有可显示内容。\n");
        return 1;
    }
    urgent = order_list_most_urgent(list);
    printf("\n区域        单号              截止时间    状态\n");
    printf("------------------------------------------------\n");
    for (i = 0; i < group->count; ++i) {
        group_print_one(list, group->ids[i], urgent, "主显示组");
    }
    for (i = 0; i < group->extra_count; ++i) {
        group_print_one(list, group->extra_ids[i], urgent, "追加栏");
    }
    printf("当前主组 %zu 单，追加栏 %zu 单；取走一单不会自动补满五单。\n",
           group->count, group->extra_count);
    return 1;
}

/* 追加栏容量不足时扩容，新增数量不确定，所以不限制只能插一次。 */
static int group_reserve_extra(GroupState *group, size_t need) {
    size_t new_capacity;
    char (*new_ids)[ORDER_ID_LEN];
    if (need <= group->extra_capacity) {
        return 1;
    }
    new_capacity = group->extra_capacity == 0 ? 4 : group->extra_capacity;
    while (new_capacity < need) {
        new_capacity *= 2;
    }
    new_ids = realloc(group->extra_ids, new_capacity * sizeof(*new_ids));
    if (new_ids == NULL) {
        return 0;
    }
    group->extra_ids = new_ids;
    group->extra_capacity = new_capacity;
    return 1;
}

/* 主组未满时按截止时间插到正确位置，新来且最急的包裹自然排第一。 */
static int group_insert_main(GroupState *group, const OrderList *list,
                             const Order *order) {
    size_t position = 0;
    while (position < group->count) {
        const Order *current = find_order(list, group->ids[position]);
        if (current != NULL && order->deadline < current->deadline) {
            break;
        }
        position++;
    }
    if (position < group->count) {
        memmove(&group->ids[position + 1], &group->ids[position],
                (group->count - position) * sizeof(group->ids[0]));
    }
    strcpy(group->ids[position], order->id);
    group->count++;
    return (int)position + 1;
}

/* 追加栏内部也按时间排序，保证全局最紧急判断和显示顺序一致。 */
static int group_insert_extra(GroupState *group, const OrderList *list,
                              const Order *order) {
    size_t position = 0;
    if (!group_reserve_extra(group, group->extra_count + 1)) {
        return 0;
    }
    while (position < group->extra_count) {
        const Order *current = find_order(list, group->extra_ids[position]);
        if (current != NULL && order->deadline < current->deadline) {
            break;
        }
        position++;
    }
    if (position < group->extra_count) {
        memmove(&group->extra_ids[position + 1], &group->extra_ids[position],
                (group->extra_count - position) * sizeof(group->extra_ids[0]));
    }
    strcpy(group->extra_ids[position], order->id);
    group->extra_count++;
    return (int)position + 1;
}

/*
 * 投件后的插队规则：
 * 1. 新件必须比当前显示区最后一单更紧急，才需要插进显示区。
 * 2. 主组未满就插主组，主组已满就插追加栏。
 * 3. 不够紧急的新件留在订单库等待，不改变当前显示区。
 */
int group_on_deposit(GroupState *group, const OrderList *list, const Order *order,
                     char *report, size_t report_size) {
    const Order *last;
    int position;

    if (group->count == 0 && group->extra_count == 0) {
        snprintf(report, report_size,
                 "特殊报备：当前显示区为空，新包裹已入库，下次显示时调入新组。");
        return 1;
    }

    /* 追加栏存在时它是显示区队尾，否则主组最后一单是队尾。 */
    if (group->extra_count > 0) {
        last = find_order(list, group->extra_ids[group->extra_count - 1]);
    } else {
        last = find_order(list, group->ids[group->count - 1]);
    }
    if (last == NULL) {
        snprintf(report, report_size, "系统错误：显示组里的订单已经找不到。");
        return 0;
    }

    /* 新件不比显示区队尾更紧急，就留在订单库，不打扰当前组。 */
    if (order->deadline >= last->deadline) {
        snprintf(report, report_size,
                 "新包裹不早于当前显示区队尾，留在订单库等待后续分组。");
        return 1;
    }

    /* 主组有位置就插主组；主组空但追加栏仍在时，不能越过追加栏填主组。 */
    if (group->count > 0 && group->count < GROUP_SIZE) {
        position = group_insert_main(group, list, order);
        snprintf(report, report_size,
                 "特殊报备：主显示组未满，新包裹更紧急，已插入主组第 %d 位。",
                 position);
        return 1;
    }

    position = group_insert_extra(group, list, order);
    if (position == 0) {
        snprintf(report, report_size, "内存不足，新包裹无法进入追加栏。");
        return 0;
    }
    snprintf(report, report_size,
             "特殊报备：主显示组不可用或已满，新包裹更紧急，已插入追加栏第 %d 位。",
             position);
    return 1;
}

/* 从主组或追加栏删除已取走的单号，其他成员向前补位但不从订单库补新件。 */
int group_remove(GroupState *group, const char *id) {
    size_t i;
    for (i = 0; i < group->count; ++i) {
        if (strcmp(group->ids[i], id) == 0) {
            if (i + 1 < group->count) {
                memmove(&group->ids[i], &group->ids[i + 1],
                        (group->count - i - 1) * sizeof(group->ids[0]));
            }
            group->count--;
            return 1;
        }
    }
    for (i = 0; i < group->extra_count; ++i) {
        if (strcmp(group->extra_ids[i], id) == 0) {
            if (i + 1 < group->extra_count) {
                memmove(&group->extra_ids[i], &group->extra_ids[i + 1],
                        (group->extra_count - i - 1) * sizeof(group->extra_ids[0]));
            }
            group->extra_count--;
            return 1;
        }
    }
    return 0;
}

/* 从小到大检查柜门，只推荐第一个可存柜号。 */
void cabinet_print_availability(const CabinetState *state) {
    int i;
    for (i = 0; i < CABINET_COUNT; ++i) {
        if (!state->occupied[i]) {
            printf("推荐存放柜号：%d\n", i);
            return;
        }
    }
    printf("特殊报备：当前没有空闲柜门，无法投件。\n");
}

/* 把全部柜门设为空闲，并清空每个柜门记录的单号。 */
void cabinet_init(CabinetState *state) {
    int i;
    for (i = 0; i < CABINET_COUNT; ++i) {
        state->occupied[i] = 0;
        state->order_id[i][0] = '\0';
    }
}

/* 根据订单文件重建柜门状态，发现重复占用就初始化失败。 */
int cabinet_build(CabinetState *state, const OrderList *list) {
    size_t i;
    cabinet_init(state);
    for (i = 0; i < list->size; ++i) {
        if (!cabinet_occupy(state, list->items[i].cabinet, list->items[i].id)) {
            return 0;
        }
    }
    return 1;
}

/* 合法柜号且已占用时返回 1，其余情况返回 0。 */
int cabinet_is_occupied(const CabinetState *state, int cabinet) {
    if (cabinet < 0 || cabinet >= CABINET_COUNT) {
        return 0;
    }
    return state->occupied[cabinet];
}

/* 只有合法且空闲的柜门才能占用，占用时同时记录放入的单号。 */
int cabinet_occupy(CabinetState *state, int cabinet, const char *order_id) {
    if (cabinet < 0 || cabinet >= CABINET_COUNT || state->occupied[cabinet]) {
        return 0;
    }
    state->occupied[cabinet] = 1;
    strcpy(state->order_id[cabinet], order_id);
    return 1;
}

/* 取件后释放柜门并删除柜门上的单号，之后这个柜门可以再次投件。 */
int cabinet_release(CabinetState *state, int cabinet) {
    if (cabinet < 0 || cabinet >= CABINET_COUNT || !state->occupied[cabinet]) {
        return 0;
    }
    state->occupied[cabinet] = 0;
    state->order_id[cabinet][0] = '\0';
    return 1;
}

#include "order_system.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 哈希表初始容量使用质数，能让常见的字符串哈希分布更均匀。 */
#define INITIAL_HASH_CAPACITY 53

/* 槽位有三种状态：从未使用、正在使用、曾经使用但已删除。 */
typedef enum {
    SLOT_EMPTY,
    SLOT_USED,
    SLOT_DELETED
} SlotState;

/* 一个哈希槽保存单号和订单数组下标，查询时不用再扫描全部订单。 */
typedef struct {
    char id[ORDER_ID_LEN];
    size_t order_index;
    SlotState state;
} HashSlot;

/* HashTable 是开放寻址哈希表，slots 是槽数组，size 是仍在使用的订单数。 */
typedef struct {
    HashSlot *slots;
    size_t capacity;
    size_t size;
} HashTable;

/* 用户身份决定进入哪套菜单，只限制功能入口，不改变订单和柜门数据。 */
typedef enum {
    ROLE_SENDER = 1,
    ROLE_RECEIVER = 2
} UserRole;

/* App 把订单库、哈希索引、柜门状态和当前显示组聚在一起，方便各业务函数共享。 */
typedef struct {
    OrderList orders;
    HashTable index;
    CabinetState cabinets;
    GroupState group;
} App;

/* djb2 字符串哈希：把单号转成整数，后面再对哈希容量取余得到槽位。 */
static size_t hash_string(const char *id) {
    size_t value = 5381;
    while (*id != '\0') {
        value = value * 33 + (unsigned char)*id++;
    }
    return value;
}

/* 初始化空哈希表，使用前先让指针和数量都归零。 */
static void hash_init(HashTable *table) {
    table->slots = NULL;
    table->capacity = 0;
    table->size = 0;
}

/* 释放哈希槽数组，程序退出时调用。 */
static void hash_free(HashTable *table) {
    free(table->slots);
    hash_init(table);
}

/* 申请指定数量的空槽，calloc 会把状态自动清成 SLOT_EMPTY。 */
static int allocate_slots(HashTable *table, size_t capacity) {
    HashSlot *slots = calloc(capacity, sizeof(HashSlot));
    if (slots == NULL) {
        return 0;
    }
    free(table->slots);
    table->slots = slots;
    table->capacity = capacity;
    table->size = 0;
    return 1;
}

/* 已知表内没有重复单号时直接插入，主要用于建表和扩容后的搬迁。 */
static void insert_without_growth(HashTable *table, const char *id,
                                  size_t order_index) {
    size_t position = hash_string(id) % table->capacity;
    while (table->slots[position].state == SLOT_USED) {
        position = (position + 1) % table->capacity;
    }
    strcpy(table->slots[position].id, id);
    table->slots[position].order_index = order_index;
    table->slots[position].state = SLOT_USED;
    table->size++;
}

/* 容量太满时翻倍，并把旧槽中仍有效的订单重新散列到新表。 */
static int grow_hash(HashTable *table) {
    HashSlot *old_slots = table->slots;
    size_t old_capacity = table->capacity;
    size_t old_size = table->size;
    size_t i;

    table->slots = NULL;
    table->capacity = 0;
    table->size = 0;
    if (!allocate_slots(table, old_capacity * 2)) {
        table->slots = old_slots;
        table->capacity = old_capacity;
        table->size = old_size;
        return 0;
    }
    for (i = 0; i < old_capacity; ++i) {
        if (old_slots[i].state == SLOT_USED) {
            insert_without_growth(table, old_slots[i].id,
                                  old_slots[i].order_index);
        }
    }
    free(old_slots);
    return 1;
}

/* 插入新单号；线性探测解决冲突，删除标记可以优先复用。 */
static int hash_insert(HashTable *table, const char *id, size_t order_index) {
    size_t position;
    size_t first_deleted = 0;
    int found_deleted = 0;

    if (table->capacity == 0 && !allocate_slots(table, INITIAL_HASH_CAPACITY)) {
        return 0;
    }
    if ((table->size + 1) * 10 >= table->capacity * 7 && !grow_hash(table)) {
        return 0;
    }

    position = hash_string(id) % table->capacity;
    while (table->slots[position].state != SLOT_EMPTY) {
        if (table->slots[position].state == SLOT_USED &&
            strcmp(table->slots[position].id, id) == 0) {
            return 0;
        }
        if (table->slots[position].state == SLOT_DELETED && !found_deleted) {
            first_deleted = position;
            found_deleted = 1;
        }
        position = (position + 1) % table->capacity;
    }
    if (found_deleted) {
        position = first_deleted;
    }
    strcpy(table->slots[position].id, id);
    table->slots[position].order_index = order_index;
    table->slots[position].state = SLOT_USED;
    table->size++;
    return 1;
}

/* 根据单号找订单下标，遇到从未使用的空槽就说明后面不可能再有目标。 */
static int hash_find(const HashTable *table, const char *id, size_t *order_index) {
    size_t position;
    size_t checked = 0;
    if (table->capacity == 0) {
        return 0;
    }
    position = hash_string(id) % table->capacity;
    while (checked++ < table->capacity &&
           table->slots[position].state != SLOT_EMPTY) {
        if (table->slots[position].state == SLOT_USED &&
            strcmp(table->slots[position].id, id) == 0) {
            *order_index = table->slots[position].order_index;
            return 1;
        }
        position = (position + 1) % table->capacity;
    }
    return 0;
}

/* 删除时只打删除标记，不能把槽改成完全空，否则同一条冲突链会被截断。 */
static int hash_remove(HashTable *table, const char *id) {
    size_t index;
    size_t position;
    if (!hash_find(table, id, &index)) {
        return 0;
    }
    position = hash_string(id) % table->capacity;
    while (table->slots[position].state != SLOT_EMPTY) {
        if (table->slots[position].state == SLOT_USED &&
            strcmp(table->slots[position].id, id) == 0) {
            table->slots[position].state = SLOT_DELETED;
            table->slots[position].id[0] = '\0';
            table->size--;
            return 1;
        }
        position = (position + 1) % table->capacity;
    }
    return 0;
}

/* 数组删除订单后下标会变化，所以重建整张哈希表，保证下标全部重新对应。 */
static int hash_rebuild(HashTable *table, const OrderList *list) {
    size_t i;
    size_t capacity = INITIAL_HASH_CAPACITY;
    while ((list->size + 1) * 10 >= capacity * 7) {
        capacity *= 2;
    }
    if (!allocate_slots(table, capacity)) {
        return 0;
    }
    for (i = 0; i < list->size; ++i) {
        insert_without_growth(table, list->items[i].id, i);
    }
    return 1;
}

/* 每次日志都立即打开、写入、关闭，程序突然退出时也已经落盘。 */
static void log_record(const char *action, const char *id,
                       const char *result, const char *detail) {
    char now[32];
    FILE *file;
    if (!system_format_now(now, sizeof(now))) {
        strcpy(now, "本机时间读取失败");
    }
    file = fopen(LOG_FILENAME, "a");
    if (file == NULL) {
        printf("特殊报备：无法写入 %s，本次操作仍会给出终端结果。\n", LOG_FILENAME);
        return;
    }
    fprintf(file, "[%s] %s 单号=%s 结果=%s 详情=%s\n",
            now, action, id[0] == '\0' ? "-" : id, result, detail);
    fclose(file);
}

/* 清掉 scanf 留在缓冲区里的错误字符，防止下一次菜单读取继续失败。 */
static void clear_input(void) {
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF) {
    }
}

/* 单号固定是 HT 加四位数字，比如 HT1001，多一位少一位都不行。 */
static int order_id_format_valid(const char *id) {
    size_t i;
    if (strlen(id) != 6 || id[0] != 'H' || id[1] != 'T') {
        return 0;
    }
    for (i = 2; i < 6; ++i) {
        if (!isdigit((unsigned char)id[i])) {
            return 0;
        }
    }
    return 1;
}

/* 启动后的身份选择：返回 1 送件、2 取件、0 退出，输入错误会重新询问。 */
static UserRole choose_role(void) {
    int choice;
    for (;;) {
        printf("\n========== 请选择你的身份 ==========\n");
        printf("1. 我是送件人\n");
        printf("2. 我是取件人\n");
        printf("0. 退出系统\n");
        printf("请选择：");
        if (scanf("%d", &choice) != 1) {
            if (feof(stdin)) {
                printf("输入读完了，系统退出。\n");
                return (UserRole)0;
            }
            clear_input();
            printf("请输入身份编号。\n");
            continue;
        }
        if (choice == ROLE_SENDER) {
            return ROLE_SENDER;
        }
        if (choice == ROLE_RECEIVER) {
            return ROLE_RECEIVER;
        }
        if (choice == 0) {
            return (UserRole)0;
        }
        printf("没有这个身份选项，请重新选择。\n");
    }
}

/* 送件人菜单：核心是投件，查询柜号、全部订单、时间和日志作为辅助功能。 */
static void print_sender_menu(void) {
    printf("\n========== 送件人功能菜单 ==========\n");
    printf("1. 投件（先查看柜门状态）\n");
    printf("2. 根据单号查询柜号\n");
    printf("3. 按截止时间显示全部订单（不含柜号）\n");
    printf("4. 显示本机时间\n");
    printf("5. 备份日志（保留原 log.txt）\n");
    printf("0. 返回身份选择\n");
    printf("请选择：");
}

/* 取件人菜单：只能看当前组、查柜号和取件，不会出现投件入口。 */
static void print_receiver_menu(void) {
    printf("\n========== 取件人功能菜单 ==========\n");
    printf("1. 显示当前第一组和追加栏\n");
    printf("2. 根据单号查询柜号\n");
    printf("3. 取件（仅限全局最紧急包裹）\n");
    printf("4. 显示本机时间\n");
    printf("0. 返回身份选择\n");
    printf("请选择：");
}

/* 操作前重新核对本机时间，任何包裹过期都按约定拒绝本次操作并提示。 */
static int ensure_not_expired(App *app, const char *action) {
    int now = system_now_hhmm();
    size_t i;
    char detail[ERROR_MSG_LEN];
    if (now < 0) {
        printf("特殊报备：无法读取本机时间，本次%s被拒绝。\n", action);
        log_record(action, "-", "失败", "无法读取本机时间");
        return 0;
    }
    for (i = 0; i < app->orders.size; ++i) {
        const Order *order = &app->orders.items[i];
        if (order->deadline < now) {
            printf("特殊报备：单号 %s 的截止时间 %02d:%02d 已早于本机时间 %02d:%02d，本次%s被拒绝。\n",
                   order->id, order->deadline / TIME_BASE, order->deadline % TIME_BASE,
                   now / TIME_BASE, now % TIME_BASE, action);
            snprintf(detail, sizeof(detail), "存在过期包裹，截止=%02d:%02d，本机=%02d:%02d",
                     order->deadline / TIME_BASE, order->deadline % TIME_BASE,
                     now / TIME_BASE, now % TIME_BASE);
            log_record(action, order->id, "失败", detail);
            return 0;
        }
    }
    return 1;
}

/* 查询成功和失败都写日志；这是普通显示之外唯一会告诉用户柜号的查询功能。 */
static void search_order(App *app) {
    char id[ORDER_ID_LEN] = "";
    size_t index;
    char detail[ERROR_MSG_LEN];
    if (!ensure_not_expired(app, "查询")) {
        return;
    }
    printf("请输入单号：");
    if (scanf("%31s", id) != 1) {
        clear_input();
        printf("输入失败。\n");
        log_record("查询", "-", "失败", "单号输入失败");
        return;
    }
    if (!order_id_format_valid(id)) {
        printf("单号写得不对，应该是 HT 加四位数字，比如 HT1001。\n");
        log_record("查询", id, "失败", "单号格式不对");
        return;
    }
    if (hash_find(&app->index, id, &index)) {
        int cabinet = app->orders.items[index].cabinet;
        printf("单号 %s 对应柜号：%d\n", id, cabinet);
        snprintf(detail, sizeof(detail), "柜号=%d", cabinet);
        log_record("查询", id, "成功", detail);
    } else {
        printf("不存在单号为 %s 的订单。\n", id);
        log_record("查询", id, "失败", "订单不存在");
    }
}

/* 取件必须同时通过存在性、未过期和全局最紧急三道检查，然后同步四处状态。 */
static void pickup_order(App *app) {
    char id[ORDER_ID_LEN] = "";
    size_t index;
    size_t urgent;
    int cabinet;
    char detail[ERROR_MSG_LEN];

    if (!ensure_not_expired(app, "取件")) {
        return;
    }
    printf("请输入要取件的单号：");
    if (scanf("%31s", id) != 1) {
        clear_input();
        printf("输入失败。\n");
        log_record("取件", "-", "失败", "单号输入失败");
        return;
    }
    if (!order_id_format_valid(id)) {
        printf("取件失败：单号得是 HT 加四位数字，比如 HT1001。\n");
        log_record("取件", id, "失败", "单号格式不对");
        return;
    }
    if (!hash_find(&app->index, id, &index)) {
        printf("取件失败：订单 %s 不存在。\n", id);
        log_record("取件", id, "失败", "订单不存在");
        return;
    }

    urgent = order_list_most_urgent(&app->orders);
    if (urgent == app->orders.size || index != urgent) {
        printf("取件失败：当前只能取全局最紧急包裹 %s（截止 %02d:%02d）。\n",
               app->orders.items[urgent].id,
               app->orders.items[urgent].deadline / TIME_BASE,
               app->orders.items[urgent].deadline % TIME_BASE);
        snprintf(detail, sizeof(detail), "不是最紧急包裹，应先取=%s",
                 app->orders.items[urgent].id);
        log_record("取件", id, "失败", detail);
        return;
    }

    cabinet = app->orders.items[index].cabinet;
    if (!cabinet_release(&app->cabinets, cabinet) ||
        !hash_remove(&app->index, id) ||
        !order_list_remove(&app->orders, index) ||
        !hash_rebuild(&app->index, &app->orders)) {
        printf("系统错误：取件操作未能完成。\n");
        log_record("取件", id, "失败", "同步订单、柜门或哈希状态时出错");
        return;
    }

    group_remove(&app->group, id);
    snprintf(detail, sizeof(detail), "柜门=%d，已释放并同步显示组", cabinet);
    log_record("取件", id, "成功", detail);
    printf("取件成功：订单 %s 已删除，柜门 %d 已释放。\n", id, cabinet);

    if (app->group.count == 0 && app->group.extra_count == 0) {
        if (!group_load_next(&app->group, &app->orders)) {
            printf("特殊报备：当前组已空，但内存不足，下一组稍后再调入。\n");
        } else if (app->group.count > 0) {
            printf("特殊报备：当前主组和追加栏均已空，已调入下一组。\n");
        } else {
            printf("特殊报备：当前组和追加栏均已空，订单库也没有包裹了。\n");
        }
    } else {
        printf("特殊报备：当前主组剩 %zu 单，追加栏剩 %zu 单，不从下一组补位。\n",
               app->group.count, app->group.extra_count);
    }
}

/* 投件先看柜门，再逐项校验；成功后按紧急程度决定留库、插主组或进追加栏。 */
static void deposit_order(App *app) {
    Order order = {{0}, 0, 0};
    char error[ERROR_MSG_LEN];
    char report[ERROR_MSG_LEN] = "";

    if (!ensure_not_expired(app, "存件")) {
        return;
    }
    cabinet_print_availability(&app->cabinets);
    printf("请输入新订单（单号 截止时间 柜号，例如 HT1010 1830 3）：\n");
    if (scanf("%31s%d%d", order.id, &order.deadline, &order.cabinet) != 3) {
        clear_input();
        printf("输入失败：截止时间和柜号都必须是整数。\n");
        log_record("存件", order.id, "失败", "输入格式错误，时间和柜号必须为整数");
        return;
    }
    if (!order_id_format_valid(order.id)) {
        printf("投件失败：单号得是 HT 加四位数字，比如 HT1001。\n");
        log_record("存件", order.id, "失败", "单号格式不对");
        return;
    }
    if (!order_is_valid(&order, error, sizeof(error))) {
        printf("投件失败：%s。\n", error);
        log_record("存件", order.id, "失败", error);
        return;
    }
    if (!order_time_not_expired(order.deadline, error, sizeof(error))) {
        printf("投件失败：%s。\n", error);
        log_record("存件", order.id, "失败", error);
        return;
    }
    if (order_list_find_id(&app->orders, order.id) >= 0) {
        printf("投件失败：单号 %s 已存在。\n", order.id);
        log_record("存件", order.id, "失败", "单号重复");
        return;
    }
    if (order_list_find_deadline(&app->orders, order.deadline) >= 0) {
        printf("投件失败：截止时间 %02d:%02d 已被其他包裹使用。\n",
               order.deadline / TIME_BASE, order.deadline % TIME_BASE);
        log_record("存件", order.id, "失败", "截止时间重复");
        return;
    }
    if (cabinet_is_occupied(&app->cabinets, order.cabinet)) {
        printf("投件失败：柜门 %d 已被占用。\n", order.cabinet);
        log_record("存件", order.id, "失败", "柜门已占用");
        return;
    }
    if (!order_list_append(&app->orders, &order)) {
        printf("投件失败：内存不足。\n");
        log_record("存件", order.id, "失败", "订单数组内存不足");
        return;
    }
    if (!cabinet_occupy(&app->cabinets, order.cabinet, order.id) ||
        !hash_insert(&app->index, order.id, app->orders.size - 1) ||
        !group_on_deposit(&app->group, &app->orders, &order,
                          report, sizeof(report))) {
        printf("系统错误：新订单已写入，但显示组或索引同步失败，请重启检查。\n");
        log_record("存件", order.id, "失败", "订单已写入，但索引或显示组同步失败");
        return;
    }

    printf("投件成功：%s 已放入柜门 %d。\n", order.id, order.cabinet);
    if (report[0] != '\0') {
        printf("%s\n", report);
    }
    snprintf(error, sizeof(error), "柜号=%d，显示区安排已输出到终端", order.cabinet);
    log_record("存件", order.id, "成功", error);
}

/* 显示当前组之前也检查时间，过期时不在列表里假装它还能正常取出。 */
static void display_group(App *app) {
    if (!ensure_not_expired(app, "显示当前组")) {
        return;
    }
    group_print(&app->group, &app->orders);
}

/* 把本机时间完整显示出来，便于用户制作不会过期的测试 txt。 */
static void show_system_time(void) {
    char now[32];
    if (system_format_now(now, sizeof(now))) {
        int hhmm = system_now_hhmm();
        printf("本机时间：%s，现在 %d 点 %d 分。\n", now,
               hhmm / TIME_BASE, hhmm % TIME_BASE);
    } else {
        printf("无法读取本机时间。\n");
    }
}

/* 把当前日志逐字节复制到带时间戳的新文件，原 log.txt 保留并继续追加。 */
static void backup_log(void) {
    char now[32];
    char compact[24];
    char backup[BACKUP_NAME_LEN];
    char detail[ERROR_MSG_LEN];
    size_t i;
    size_t j = 0;
    int suffix = 0;
    FILE *source;
    FILE *target;
    unsigned char buffer[4096];
    size_t count;

    if (!system_format_now(now, sizeof(now))) {
        printf("备份失败：无法读取本机时间。\n");
        log_record("日志备份", "-", "失败", "无法读取本机时间");
        return;
    }
    for (i = 0; now[i] != '\0' && j < sizeof(compact) - 1; ++i) {
        if (now[i] >= '0' && now[i] <= '9') {
            compact[j++] = now[i];
        }
    }
    compact[j] = '\0';

    /* 确保 log.txt 存在，即使还没有操作日志，也能备份出一个空文件。 */
    source = fopen(LOG_FILENAME, "a");
    if (source != NULL) {
        fclose(source);
    }

    do {
        if (suffix == 0) {
            snprintf(backup, sizeof(backup), "log_backup_%s.txt", compact);
        } else {
            snprintf(backup, sizeof(backup), "log_backup_%s_%d.txt", compact, suffix);
        }
        suffix++;
        target = fopen(backup, "r");
        if (target != NULL) {
            fclose(target);
        }
    } while (target != NULL);

    source = fopen(LOG_FILENAME, "rb");
    target = fopen(backup, "wb");
    if (source == NULL || target == NULL) {
        printf("备份失败：无法打开源日志或目标备份文件。\n");
        if (source != NULL) fclose(source);
        if (target != NULL) fclose(target);
        log_record("日志备份", "-", "失败", "文件打开失败");
        return;
    }
    while ((count = fread(buffer, 1, sizeof(buffer), source)) > 0) {
        if (fwrite(buffer, 1, count, target) != count) {
            printf("备份失败：写入备份文件时出错。\n");
            fclose(source);
            fclose(target);
            log_record("日志备份", "-", "失败", "备份写入失败");
            return;
        }
    }
    fclose(source);
    fclose(target);
    printf("日志备份成功：%s，原 %s 保留并继续追加。\n", backup, LOG_FILENAME);
    snprintf(detail, sizeof(detail), "备份文件=%s，原日志保留", backup);
    log_record("日志备份", "-", "成功", detail);
}

/* 初始化各模块并进入身份、功能两层菜单，切换身份不会清空订单和当前显示组。 */
static int app_run(const char *filename) {
    App app;
    char error[ERROR_MSG_LEN];
    int choice;
    int loaded = 0;
    size_t i;

    order_list_init(&app.orders);
    hash_init(&app.index);
    cabinet_init(&app.cabinets);
    group_init(&app.group);

    for (;;) {
        UserRole role = choose_role();
        if ((int)role == 0) {
            order_list_free(&app.orders);
            hash_free(&app.index);
            group_free(&app.group);
            printf("系统已退出。\n");
            return 0;
        }

        /* 第一次选定身份后才读取文件，之后切换身份继续共享同一份运行数据。 */
        if (!loaded) {
            if (!storage_load_orders(filename, &app.orders, error, sizeof(error))) {
                printf("读取失败：%s\n", error);
                order_list_free(&app.orders);
                hash_free(&app.index);
                group_free(&app.group);
                return 1;
            }
            /* 文件里的单号也得守 HT+四位数字的规矩，有一条不对就不加载。 */
            for (i = 0; i < app.orders.size; ++i) {
                if (!order_id_format_valid(app.orders.items[i].id)) {
                    printf("读取失败：单号 %s 不是 HT 加四位数字的格式。\n",
                           app.orders.items[i].id);
                    order_list_free(&app.orders);
                    hash_free(&app.index);
                    group_free(&app.group);
                    return 1;
                }
            }
            if (!cabinet_build(&app.cabinets, &app.orders) ||
                !hash_rebuild(&app.index, &app.orders) ||
                !group_load_next(&app.group, &app.orders)) {
                printf("系统初始化失败。\n");
                order_list_free(&app.orders);
                hash_free(&app.index);
                group_free(&app.group);
                return 1;
            }
            loaded = 1;
            printf("成功读取 %zu 条订单，数据文件：%s\n", app.orders.size, filename);
            show_system_time();
        }

        for (;;) {
            if (role == ROLE_SENDER) {
                print_sender_menu();
            } else {
                print_receiver_menu();
            }
            if (scanf("%d", &choice) != 1) {
                if (feof(stdin)) {
                    printf("输入读完了，系统退出。\n");
                    order_list_free(&app.orders);
                    hash_free(&app.index);
                    group_free(&app.group);
                    return 0;
                }
                clear_input();
                printf("请输入菜单编号。\n");
                continue;
            }
            if (choice == 0) {
                printf("已返回身份选择，当前订单和显示组保持不变。\n");
                break;
            }

            if (role == ROLE_SENDER) {
                switch (choice) {
                    case 1:
                        deposit_order(&app);
                        break;
                    case 2:
                        search_order(&app);
                        break;
                    case 3:
                        if (ensure_not_expired(&app, "显示全部订单")) {
                            sorting_print_all(&app.orders);
                        }
                        break;
                    case 4:
                        show_system_time();
                        break;
                    case 5:
                        backup_log();
                        break;
                    default:
                        printf("没有这个送件人菜单选项。\n");
                }
            } else {
                switch (choice) {
                    case 1:
                        display_group(&app);
                        break;
                    case 2:
                        search_order(&app);
                        break;
                    case 3:
                        pickup_order(&app);
                        break;
                    case 4:
                        show_system_time();
                        break;
                    default:
                        printf("没有这个取件人菜单选项。\n");
                }
            }

        }
    }
}

/* 默认读取 orders.txt，也允许用命令行参数指定其他测试文件。 */
int main(int argc, char *argv[]) {
    const char *filename = argc > 1 ? argv[1] : "orders.txt";
    return app_run(filename);
}

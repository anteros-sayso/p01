
#ifndef ORDER_SYSTEM_H
#define ORDER_SYSTEM_H

#include<stddef.h>

/*--------------------宏定义--------------------*/
#define ORDER_ID_LEN 32
#define CABINET_COUNT 1000
#define GROUP_SIZE 5

#define BACKUP_NAME_LEN 128
#define ERROR_MSG_LEN 256
#define INPUT_LINE_LEN 128

#define TIME_BASE 100
#define HOURS_PER_DAY 24
#define MINUTES_PER_HOUR 60
#define MINUTES_PER_DAY (HOURS_PER_DAY * MINUTES_PER_HOUR)

#define SORT_INSERTION_THRESHOLD 32
#define LOG_FILENAME"log.txt"


/*--------------------结构体--------------------*/

//单个包裹本身
typedef struct
{
    char id[ORDER_ID_LEN];
    int deadline;//HHMM int形式，代表HH：MM时间
    int cabinet;//柜号0-25
}Order;

//订单数组
typedef struct
{
    Order *items;//动态数组首地址
    size_t size;//保存订单数
    size_t capacity;//当前已申请的容量
}OrderList;

//柜门状态表
typedef struct
{
  int occupied[CABINET_COUNT];
  char order_id[CABINET_COUNT][ORDER_ID_LEN];
}CabinetState;

//当前显示组
/*ids是主显示组，extra_ids是追加栏
只有count和extra_count同时为零，才调出下一组
*/
typedef struct
{
    char ids[GROUP_SIZE][ORDER_ID_LEN];
    size_t count;
    char(*extra_ids)[ORDER_ID_LEN];
    size_t extra_count;
    size_t extra_capacity;
}GroupState;

/*--------------------函数调用data.c--------------------*/
//data.c订单数据和txt文件读取以及时间
void order_list_init(OrderList *list);
void order_list_free(OrderList *list);
int order_list_append(OrderList *list,const Order *order);
int order_list_remove(OrderList *list,size_t index);
int order_list_find_id(const OrderList *list,const char *id);
int order_list_find_cabinet(const OrderList *list,int cabinet);
int order_list_find_deadline(const OrderList *list,int deadline);
size_t order_list_most_urgent(const OrderList *list);
int order_is_valid(const Order *order,char *error,size_t error_size);
int order_time_not_expired(int deadline,char *error,size_t error_size);
int system_now_hhmm(void);
int system_format_now(char *buffer,size_t buffer_size);
void order_print(const Order *order);
int storage_load_orders(const char *filename,OrderList *list,char *error,size_t error_size);

/*--------------------函数调用algorithm.c--------------------*/
//algorithm.c排序，最急五单，柜门状态
int sorting_orders_by_deadline(Order *items, size_t size);
void sorting_print_all(const OrderList *list);
void group_init(GroupState *group);
void group_free(GroupState *group);
int group_load_next(GroupState *group,const OrderList *list);
int group_print(GroupState *group,const OrderList *list);
int group_on_deposit(GroupState *group,const OrderList *list,const Order *order,char *report,size_t report_size);
int group_remove(GroupState *group,const char *id);
void cabinet_print_availability(const CabinetState *state);
void cabinet_init(CabinetState *state);
int cabinet_build(CabinetState *state,const OrderList *list);
int cabinet_is_occupied(const CabinetState *state,int cabinet);
int cabinet_occupy(CabinetState *state,int cabinet,const char *order_id);
int cabinet_release(CabinetState *state,int cabinet);


#endif // ORDER_SYSTEM_H

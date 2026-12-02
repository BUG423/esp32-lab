#ifndef TEST_GPIO_H
#define TEST_GPIO_H
#include "idf_types.h"
#define GPIO_NUM_MAX 49
#define GPIO_IS_VALID_OUTPUT_GPIO(n) ((n)>=0 && (n)<GPIO_NUM_MAX && !((n)>=22 && (n)<=25) && (n)!=46)
typedef int gpio_num_t;
typedef enum { GPIO_MODE_INPUT=1,GPIO_MODE_OUTPUT=2 } gpio_mode_t;
typedef enum { GPIO_INTR_DISABLE,GPIO_INTR_POSEDGE,GPIO_INTR_NEGEDGE,GPIO_INTR_LOW_LEVEL,GPIO_INTR_HIGH_LEVEL } gpio_int_type_t;
enum { GPIO_PULLUP_DISABLE,GPIO_PULLDOWN_DISABLE=0 };
typedef struct { uint64_t pin_bit_mask; gpio_mode_t mode; int pull_up_en,pull_down_en; gpio_int_type_t intr_type; } gpio_config_t;
esp_err_t gpio_config(const gpio_config_t *config);
esp_err_t gpio_reset_pin(gpio_num_t id);
esp_err_t gpio_set_direction(gpio_num_t id,gpio_mode_t mode);
esp_err_t gpio_set_level(gpio_num_t id,uint32_t level);
int gpio_get_level(gpio_num_t id);
esp_err_t gpio_install_isr_service(int flags);
esp_err_t gpio_set_intr_type(gpio_num_t id,gpio_int_type_t type);
esp_err_t gpio_isr_handler_add(gpio_num_t id,void (*fn)(void *),void *arg);
esp_err_t gpio_isr_handler_remove(gpio_num_t id);
esp_err_t gpio_intr_enable(gpio_num_t id);
esp_err_t gpio_intr_disable(gpio_num_t id);
#endif

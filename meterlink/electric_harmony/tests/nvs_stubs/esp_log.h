#ifndef ML_TEST_ESP_LOG_H
#define ML_TEST_ESP_LOG_H
void ml_test_log(const char *tag, const char *format, ...)
    __attribute__((format(printf, 2, 3)));
#define ESP_LOGW(...) ml_test_log(__VA_ARGS__)
#define ESP_LOGE(...) ml_test_log(__VA_ARGS__)
#define ESP_LOGI(...) ml_test_log(__VA_ARGS__)
#endif

/* Test execution bridge, NOT the OpenHarmony HCTest framework or OS.
 * Only the registration macros needed by the two unmodified upstream ACTS
 * files are supported. Their case bodies have no TEST_ASSERT statements.
 * No OpenHarmony kernel, SAMGR, parameter service or init API is emulated. */
#ifndef ML_OH_API_CASE_BRIDGE_H
#define ML_OH_API_CASE_BRIDGE_H
#include <stdio.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
typedef BOOL (*MlFixture)(void);
typedef void (*MlCaseBody)(void);
void ml_register_case(const char *suite,const char *name,MlCaseBody run,MlFixture setup,MlFixture teardown);
unsigned ml_run_upstream_cases(void);
unsigned ml_upstream_failures(void);
#define LITE_TEST_SUIT(subsystem,module,suite)
#define LITE_TEST_CASE(suite,name,flags) \
    static void name##_body(void); \
    static void __attribute__((constructor)) name##_register(void) { \
        ml_register_case(#suite,#name,name##_body,suite##SetUp,suite##TearDown); \
    } \
    static void name##_body(void)
#define RUN_TEST_SUITE(suite)
#endif

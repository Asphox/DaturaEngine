#ifndef DTR_DEFINES_H
#define DTR_DEFINES_H

#if defined(__BMI2__) || (defined(_MSC_VER) && defined(__AVX2__))
#define HAS_BMI2 1
#else
#define HAS_BMI2 0
#endif

#endif // DTR_DEFINES_H

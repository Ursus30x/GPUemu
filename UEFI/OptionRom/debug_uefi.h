#ifndef DEBUG_UEFI_H
#define DEBUG_UEFI_H

#include <Library/UefiLib.h>

// Non-fatal debug assertions (available in both DEBUG and RELEASE with -DASSERTS_ENABLED)
#ifdef ASSERTS_ENABLED
  #define DEBUG_ASSERT(cond) \
      do { \
          if (!(cond)) { \
              AsciiPrint ("[ASSERT FAILED] (%a) at %a:%d (%a)\n", \
                          #cond, __FILE__, __LINE__, __func__); \
          } \
      } while (0)
  #define DEBUG_ASSERT_MSG(cond, fmt, ...) \
      do { \
          if (!(cond)) { \
              AsciiPrint ("[ASSERT FAILED] (%a) at %a:%d (%a): " fmt "\n", \
                          #cond, __FILE__, __LINE__, __func__, ##__VA_ARGS__); \
          } \
      } while (0)
#else
  #define DEBUG_ASSERT(cond)               do {} while (0)
  #define DEBUG_ASSERT_MSG(cond, fmt, ...) do {} while (0)
#endif

#endif /* DEBUG_UEFI_H */

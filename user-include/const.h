/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Kernel constants
 * Desktop Core Component
 ****************************************/

#ifndef CONST_H_131F182
#define CONST_H_131F182

typedef int Flags;

#define FAILURE(x) ((x) < 0)
#define SUCCESS(x) ((x) >= 0)
#define RETURN_FAILURE(x)                                                                                              \
  {                                                                                                                    \
    int ret = (x);                                                                                                     \
    if (ret < 0)                                                                                                       \
      return ret;                                                                                                      \
  }
#define RETURN_FAILURE_STATUS(x)                                                                                       \
  {                                                                                                                    \
    Status ret = (x);                                                                                                  \
    if (ret < 0)                                                                                                       \
      return ret;                                                                                                      \
  }
#define MIN(x, y) ((x) < (y) ? (x) : (y))
#define MAX(x, y) ((x) > (y) ? (x) : (y))

namespace Desktop {
enum Status {
  STATUS_END_OF_FILE = 1,
  STATUS_OK = 0,
  STATUS_NOT_FOUND = -1,
  WAIT_FOR_OBJECT = 2,
  DIRECTORY_NOT_EMPTY = 3,
  STATUS_INVALID_PARAMETER = -4,
  INVALID_IMAGE = 5,
  OUT_OF_MEMORY = 6,
  STATUS_NOT_IMPLEMENTED = -7,
  STATUS_INVALID_HANDLE = -8,
  OBJECT_IN_USE = 9,
  STATUS_READ_ERROR = -10,
  STATUS_WRITE_ERROR = -11,
  OUT_OF_RANGE = 12,
  NOT_A_DIRECTORY = 13,
  NOT_A_FILESYSTEM = 14,
  INVALID_OBJECT_POINTER = 15,
  INCORRECT_TYPE = 16,
  COULD_NOT_CREATE_DEVICE = 17,
  INVALID_NAME = 18,
  DUPLICATE_NAME = 19,
  DEVICE_ERROR = 20,
  INVALID_FILESYSTEM = 21,
  STATUS_INVALID_OBJECT = -22,
  NOT_A_FILE = 22,
  STATUS_ACCESS_DENIED = -23,
  STATUS_ALREADY_EXISTS = -24,
  WAIT_TIMED_OUT = -1,
  NO_WAITS = -2
};

enum MemoryFlags { NONE = 0, READ_ONLY = 1, LARGE_PAGES = 8, IMMEDIATE_ALLOCATION = 16, COPY_ON_WRITE = 128 };

enum AttributeType { ATTR_NOT_FOUND = 0, INTEGER = 1, STRING = 2, DATA = 3, BOOLEAN = 4 };

enum OpenFlags { NOT_PERSISTENT = 2, DIRECTORY = 4, WAIT = 8, OVERWRITE = 16 };

enum SysCall {
  DEBUG = 0,
  OB_OPEN = 1,
  MM_ALLOCATE_VIRTUAL_MEMORY = 2,
  OBJECT_WRITE = 3,
  PS_SLEEP = 4,
  THREAD_TERMINATE = 5,
  PS_GET_CURRENT_THREAD = 6,
  DEVICE_CONTROL = 7,
  CREATE_PROCESS = 8,
  OBJECT_READ = 9,
  OB_GET_CURRENT_DIRECTORY = 10,
  OB_CHANGE_DIRECTORY = 11,
  OBJECT_GET_NAME = 12,
  KE_SHUTDOWN = 13,
  PROCESS_TERMINATE = 14,
  PS_GET_CURRENT_PROCESS = 15,
  PS_GET_ERROR = 16,
  PROCESS_GET_WORKING_DIRECTORY = 17,
  PROCESS_GET_PARENT_PROCESS = 18,
  OBJECT_GET_NEXT_CHILD = 19,
  OBJECT_RESET = 20,
  TIMER_GET_TIME_REMAINING = 21,
  OB_DELETE = 22,
  PROCESS_GET_PROCESS_NAME = 23,
  PROCESS_GET_ARGUMENTS = 24,
  OBJECT_RESET_ATTRIBUTES = 25,
  OBJECT_GET_SIZE = 26,
  OBJECT_CLOSE = 27,
  PROCESS_GET_PRIORITY = 28,
  PROCESS_SET_PRIORITY = 29,
  THREAD_SET_PRIORITY = 30,
  THREAD_GET_PRIORITY = 31,
  THREAD_SUSPEND = 32,
  THREAD_RESUME = 33,
  THREAD_GET_ABSOLUTE_PRIORITY = 34,
  PROCESS_GET_PROCESSING_TIME = 35,
  PS_YIELD = 36,
  THREAD_GET_PROCESSING_TIME = 37,
  PS_LOAD_LIBRARY = 38,
  OB_GET_FULL_PATH = 39,
  OBJECT_GET_ATTRIBUTE = 40,
  OBJECT_GET_ATTRIBUTE_SIZE = 41,
  OBJECT_SET_ATTRIBUTE = 42,
  OBJECT_GET_NEXT_ATTRIBUTE = 43,
  PS_RESOLVE_SYMBOL = 44,
  PROCESS_GET_MEMORY_USAGE = 45,
  EVENT_GET_STATUS = 46,
  EVENT_SET_STATUS = 47,
  EVENT_PULSE = 48,
  OBJECT_WAIT = 49,
  KE_GET_UPTIME = 50,
  OB_WAIT_FOR_MULTIPLE_OBJECTS = 51,
  DEVICE_ATTACH = 52,
  OB_MOUNT = 53,
  PS_RESOLVE_SYMBOL_BY_NAME = 54,
  OBJECT_SET_NAME = 55,
  OBJECT_GET_ID = 56,
  SEMAPHORE_RELEASE = 57,
  KE_GET_CURRENT_TIME = 58,
  KE_GET_VERSION = 59,
  KE_GET_SYSTEM_INFORMATION = 60,
  MAPPING_MAP = 61,
  MM_FREE_VIRTUAL_MEMORY = 62,
  OBJECT_DELETE = 63,
  FILE_SEEK = 64,
  PS_SET_ERROR = 65,
  CREATE_DRIVER = 66,
  CREATE_OBJECT = 67,
  CREATE_THREAD = 68,
  CREATE_SEMAPHORE = 69
};

enum CreateObjectMode { OPEN_ONLY = 1, CREATE_ONLY = 2, OPEN_OR_CREATE = 3 };

enum AttachPosition { ATTACH_TOP = 1, ATTACH_BOTTOM = 2 };

enum ObjectType {
  OBJECT = 1,
  DEVICE = 2,
  THREAD = 3,
  TIMER = 4,
  PROCESS = 5,
  DRIVER = 6,
  LINK = 7,
  EVENT = 8,
  SEMAPHORE = 9,
  MAPPING = 10
};

enum Color {
  Black = 0,
  Blue = 0x0100,
  Green = 0x0200,
  Cyan = 0x0300,
  Red = 0x0400,
  Magenta = 0x0500,
  Brown = 0x0600,
  White = 0x0700,
  Grey = 0x0800,
  LightBlue = 0x0900,
  LightGreen = 0x0A00,
  LightCyan = 0x0B00,
  LightRed = 0x0C00,
  LightMagenta = 0x0D00,
  Yellow = 0x0E00,
  BrightWhite = 0x0F00
};

enum CacheControl { CACHE_RESET = 10000 };

enum ConsoleControl {
  CONSOLE_SET_COLOR = 1,
  CONSOLE_SET_BACKGROUND_COLOR = 2,
  CONSOLE_WRITE_AT_POSITION = 3,
  CONSOLE_CLEAR_SCREEN = 4,
  CONSOLE_WRITE_CHARACTER = 5,
  CONSOLE_HANDLE_CONTROL_CHARACTERS = 6
};

enum FileModes { FILE_READ = 1, FILE_WRITE = 2 };

enum FileFlags { FILE_CREATE_ONLY = 1, FILE_OPEN_ONLY = 2 };

enum KeyboardControl {
  KEYBOARD_GET_CHARACTER = 1,
  KEYBOARD_SET_LIGHTS = 2,
  KEYBOARD_GET_LIGHTS = 3,
  KEYBOARD_ECHO_INPUT = 4,
  KEYBOARD_WAIT_FOR_ENTER = 5
};

enum ParallelControl { PARALLEL_READ_BITS = 1, PARALLEL_WRITE_BITS = 2 };

enum VideoControl {
  VIDEO_SET_GRAPHICS_MODE = 1,
  VIDEO_SET_PIXEL = 2,
  VIDEO_FILL_SCREEN = 3,
  VIDEO_GET_FRAMEBUFFER_ADDRESS = 4
};

enum SeekFlags { SEEK_CURRENT = 1, SEEK_BEGINNING = 2, SEEK_ENDING = 3 };

enum ThreadPriority {
  THREAD_IDLE = -31,
  THREAD_LOW = -4,
  THREAD_LOW_MEDIUM = -2,
  THREAD_MEDIUM = 0,
  THREAD_MEDIUM_HIGH = 2,
  THREAD_HIGH = 4
};

enum Priority {
  IDLE = 0,
  VERY_LOW = 2,
  LOW = 4,
  LOW_MEDIUM = 6,
  MEDIUM = 8,
  MEDIUM_HIGH = 10,
  HIGH = 12,
  VERY_HIGH = 14,
  HIGHEST = 16,
  CRITICAL_LOWEST = 17,
  CRITICAL_1 = 18,
  CRITICAL_2 = 19,
  CRITICAL_3 = 20,
  CRITICAL_4 = 21,
  CRITICAL_5 = 22,
  CRITICAL_6 = 23,
  CRITICAL_MEDIUM = 24,
  CRITICAL_7 = 25,
  CRITICAL_8 = 26,
  CRITICAL_9 = 27,
  CRITICAL_10 = 28,
  CRITICAL_11 = 29,
  CRITICAL_12 = 30,
  CRITICAL_HIGHEST = 31
};
} // namespace Desktop

#endif

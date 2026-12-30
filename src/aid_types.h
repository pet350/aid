// Part of AID the Artificial Intelligence Daemon
// aid_types.h
// Header file for portable GLib-compatible types
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_TYPES_H
#define AID_TYPES_H
#include <stdint.h>

#if defined(__has_include)
# if __has_include(<glib.h>)
#  include <glib.h>
# else
   typedef int gboolean;
   typedef char gchar;
   typedef int gint;
   typedef uint64_t guint64;
#  ifndef TRUE
#   define TRUE 1
#  endif
#  ifndef FALSE
#   define FALSE 0
#  endif
# endif
#else
   typedef int gboolean;
   typedef char gchar;
   typedef int gint;
   typedef uint64_t guint64;
#  ifndef TRUE
#   define TRUE 1
#  endif
#  ifndef FALSE
#   define FALSE 0
#  endif
#endif

#endif

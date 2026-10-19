/* hmi_library.h - public interface of hmi-library.
 *
 * Third-party headers stay out of this file on purpose. SQLite and tomlc17
 * are compiled into hmi_library.lib, so an executable that links the library
 * needs neither their headers nor their include paths.
 */

#ifndef HMI_LIBRARY_H
#define HMI_LIBRARY_H

/* Version strings of the dependencies this library was built against.
 * They exist so a freshly built executable can prove the whole chain
 * compiled and linked. Remove them once there is real work to report.
 */
const char *hmi_sqlite_version(void);
const char *hmi_toml_version(void);

#endif /* HMI_LIBRARY_H */

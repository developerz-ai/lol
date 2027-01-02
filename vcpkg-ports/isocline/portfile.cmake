# isocline is not in the vcpkg registry. Pinned to a commit and its archive's SHA512; the build
# uses our CMakeLists.txt (one static lib, no tests or shared lib) and exports isocline::isocline.
vcpkg_check_linkage(ONLY_STATIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO daanx/isocline
    REF 8d6dc1ef95b1b46711e66eb23d39d4467a0fcdac
    SHA512 cd53f4d20c0f887eb09ccb199784817345deb439e4fa5c398cb2d7587e04f68f5eddaeacf3ff80a46fa9a95af519ef89fb43030f57ba07259352f8423ec2ffcb
    HEAD_REF main
    PATCHES
        key-handler.patch # ic_set_key_handler: lol's Esc / Ctrl-C / Ctrl-O/T/S keys
        paste.patch # ic_set_paste_handler, ic_add_typed: a paste is text, typed-ahead input is kept
        rows.patch # ic_set_rows_handler, ic_set_cursor_handler: where it draws, told to the Screen
        wcwidth.patch # the same wide code points as lol's own width table
        no-color-query.patch # macOS: nothing is asked of the terminal, so no key is taken for the answer
        wake.patch # ic_set_wake_handler: a line that comes from elsewhere (LOL_LINK) while it waits for a key
        history.patch # ic_history_add_older; an older line that is changed leaves the draft alone
        typing.patch # a letter that is typed draws its own row, and several rows show at once
        picture.patch # an emoji of several code points is one character of two columns
        search.patch # Ctrl-R starts empty, and takes no line that does not match
        modified-keys.patch # Shift-Enter as xterm's modifyOtherKeys sends it
        no-locale.patch # setlocale() and a fork() on another thread deadlock on macOS
        unbound-keys.patch # Ctrl-V, Ctrl-Q, … are no text; Ctrl-U and Ctrl-L in the history search
        esc-esc.patch # Esc pressed twice, or with Alt, is Esc at once
        clear.patch # a text that Ctrl-C cleared comes back with Ctrl-Z
)

file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" DESTINATION "${SOURCE_PATH}/lol-port")

vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}/lol-port")
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME isocline CONFIG_PATH share/isocline)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include" "${CURRENT_PACKAGES_DIR}/debug/share")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")

;; For `dape', the debugger in Emacs: what F5 suggests, depending on the folder of the file.
;; dape evaluates the values when it starts, which picks the preset of the system.
((nil . ((dape-command
          . (lldb-dap compile (pcase system-type
                                ('windows-nt "cmake --preset win-clang-debug && cmake --build --preset win-clang-debug")
                                ('darwin "cmake --preset mac-debug && cmake --build --preset mac-debug")
                                (_ "cmake --preset gcc-debug && cmake --build --preset gcc-debug"))
                      :program (pcase system-type
                                 ('windows-nt "build/win-clang-debug/bin/puppetxr_example.exe")
                                 ('darwin "build/mac-debug/bin/puppetxr_example")
                                 (_ "build/gcc-debug/bin/puppetxr_example"))
                      :env (:XR_RUNTIME_JSON (expand-file-name (pcase system-type
                                                                 ('windows-nt "build/win-clang-debug/puppetxr-dev.json")
                                                                 ('darwin "build/mac-debug/puppetxr-dev.json")
                                                                 (_ "build/gcc-debug/puppetxr-dev.json"))
                                                               (dape-cwd))
                            :PUPPETXR_HEADLESS "1")))))
 ("tests" . ((nil . ((dape-command
                      . (lldb-dap compile (pcase system-type
                                            ('windows-nt "cmake --preset win-clang-debug && cmake --build --preset win-clang-debug")
                                            ('darwin "cmake --preset mac-debug && cmake --build --preset mac-debug")
                                            (_ "cmake --preset gcc-debug && cmake --build --preset gcc-debug"))
                                  :program (pcase system-type
                                             ('windows-nt "build/win-clang-debug/bin/puppetxr_tests.exe")
                                             ('darwin "build/mac-debug/bin/puppetxr_tests")
                                             (_ "build/gcc-debug/bin/puppetxr_tests"))
                                  :args ["--gtest_filter=*"]))))))
 ("tools" . ((nil . ((dape-command
                      . (lldb-dap compile (pcase system-type
                                            ('windows-nt "cmake --preset win-clang-debug && cmake --build --preset win-clang-debug")
                                            ('darwin "cmake --preset mac-debug && cmake --build --preset mac-debug")
                                            (_ "cmake --preset gcc-debug && cmake --build --preset gcc-debug"))
                                  :program (pcase system-type
                                             ('windows-nt "build/win-clang-debug/bin/puppetxrctl.exe")
                                             ('darwin "build/mac-debug/bin/puppetxrctl")
                                             (_ "build/gcc-debug/bin/puppetxrctl"))
                                  :args ["list"])))))))

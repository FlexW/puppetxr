;; For `dape', the debugger in Emacs: what F5 suggests, depending on the folder of the file.
((nil . ((dape-command
          . (lldb-dap compile "cmake --preset gcc-debug && cmake --build --preset gcc-debug"
                      :program "build/gcc-debug/bin/puppetxr_example"
                      :env (:XR_RUNTIME_JSON (expand-file-name "build/gcc-debug/puppetxr-dev.json" (dape-cwd))
                            :PUPPETXR_HEADLESS "1")))))
 ("tests" . ((nil . ((dape-command
                      . (lldb-dap compile "cmake --preset gcc-debug && cmake --build --preset gcc-debug"
                                  :program "build/gcc-debug/bin/puppetxr_tests"
                                  :args ["--gtest_filter=*"]))))))
 ("tools" . ((nil . ((dape-command
                      . (lldb-dap compile "cmake --preset gcc-debug && cmake --build --preset gcc-debug"
                                  :program "build/gcc-debug/bin/puppetxrctl"
                                  :args ["list"])))))))

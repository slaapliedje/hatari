
set(testrunner ${CMAKE_CURRENT_SOURCE_DIR}/run_test.sh)

foreach(card none trace)
 add_test(NAME vme-megaste-${card}
          COMMAND ${testrunner} $<TARGET_FILE:${APP_NAME}> vmetest megaste ${card})
 add_test(NAME vme-tt-${card}
          COMMAND ${testrunner} $<TARGET_FILE:${APP_NAME}> vmetest tt ${card} --addr24 off)
 add_test(NAME vme-tt-${card}-mmu
          COMMAND ${testrunner} $<TARGET_FILE:${APP_NAME}> vmetest tt ${card} --addr24 off --mmu on)
endforeach(card)

add_test(NAME vme-megaste-et4000
         COMMAND ${testrunner} $<TARGET_FILE:${APP_NAME}> novatest megaste et4000)
add_test(NAME vme-tt-et4000
         COMMAND ${testrunner} $<TARGET_FILE:${APP_NAME}> novatest tt et4000 --addr24 off)

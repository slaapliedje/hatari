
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

add_test(NAME vme-tt-atw800
         COMMAND ${testrunner} $<TARGET_FILE:${APP_NAME}> atwtest tt atw800 --addr24 off)
add_test(NAME vme-tt-atw800-c2
         COMMAND ${testrunner} $<TARGET_FILE:${APP_NAME}> atwtest tt atw800 c2 --addr24 off --vme-base 0xC00000)
add_test(NAME vme-tt-atw800-a4
         COMMAND ${testrunner} $<TARGET_FILE:${APP_NAME}> atwtest tt atw800 a4 --addr24 off --vme-vram 4)
add_test(NAME vme-megaste-atw800
         COMMAND ${testrunner} $<TARGET_FILE:${APP_NAME}> atwtest megaste atw800)

find_program(GM gm)
find_program(IDENTIFY identify)
if(GM OR IDENTIFY)
 add_test(NAME vme-tt-atw800-screen
          COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run_screen.sh $<TARGET_FILE:${APP_NAME}> atwshow tt atw800 --addr24 off)
 add_test(NAME vme-megaste-atw800-screen
          COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run_screen.sh $<TARGET_FILE:${APP_NAME}> atwshow megaste atw800)
endif(GM OR IDENTIFY)

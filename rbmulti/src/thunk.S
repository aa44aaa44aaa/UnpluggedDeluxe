# call16(fn, a0, a1, a2, a3, t0, t1, t2, [f12, f13]): llama a una función del juego con la pila alineada a 16 bytes.
# El juego guarda cuádruples VFPU (sv.q) en la pila y da por hecho esa alineación; el código de GCC solo garantiza 8.
    .set noreorder
    .set noat
    .text
    .global call16
    .ent call16
call16:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    move    $s0, $sp
    li      $at, -16
    and     $sp, $sp, $at
    move    $t9, $a0
    move    $a0, $a1
    move    $a1, $a2
    move    $a2, $a3
    move    $a3, $t0
    move    $t0, $t1
    move    $t1, $t2
    jalr    $t9
    move    $t2, $t3
    move    $sp, $s0
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    jr      $ra
    addiu   $sp, $sp, 16
    .end call16

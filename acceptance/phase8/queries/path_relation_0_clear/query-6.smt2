; source line 89, result unsat
; input_2020 = x
; input_2026 = y
; 
(set-info :status unknown)
(declare-fun input_2026 () (_ BitVec 32))
(declare-fun input_2020 () (_ BitVec 32))
(assert
 (let (($x13 (or (or (bvslt input_2020 (_ bv0 32)) (bvsgt input_2020 (_ bv7 32))) (bvslt input_2026 (_ bv0 32)))))
 (let (($x15 (or $x13 (bvsgt input_2026 (_ bv7 32)))))
 (not $x15))))
(assert
 (let (($x225 (bvslt input_2020 input_2026)))
 (not $x225)))
(assert
 (let (($x232 (bvsle input_2026 input_2020)))
(not $x232)))
(check-sat)

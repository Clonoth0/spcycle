; source line 95, result sat
; input_2223 = x
; input_2229 = y
; 
(set-info :status unknown)
(declare-fun input_2229 () (_ BitVec 32))
(declare-fun input_2223 () (_ BitVec 32))
(assert
 (let (($x13 (or (or (bvslt input_2223 (_ bv0 32)) (bvsgt input_2223 (_ bv7 32))) (bvslt input_2229 (_ bv0 32)))))
 (let (($x15 (or $x13 (bvsgt input_2229 (_ bv7 32)))))
 (not $x15))))
(assert
 (let (($x225 (bvslt input_2223 input_2229)))
(not $x225)))
(check-sat)

(* Uses the scheduler, so that the compiler elaborates it. *)
val ((), ()) = ForkJoin.par (fn () => (), fn () => ())

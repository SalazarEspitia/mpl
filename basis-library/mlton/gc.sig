(* Copyright (C) 1999-2008 Henry Cejtin, Matthew Fluet, Suresh
 *    Jagannathan, and Stephen Weeks.
 * Copyright (C) 1997-2000 NEC Research Institute.
 *
 * MLton is released under a HPND-style license.
 * See the file MLton-LICENSE for details.
 *)

signature MLTON_GC =
   sig
      val collect: unit -> unit
      val pack: unit -> unit
      val setMessages: bool -> unit
      val setSummary: bool -> unit
      val unpack: unit -> unit

      (* In MPL, numCopyingGCs, numMarkCompactGCs, numMinorGCs and
       * maxBytesLive are always 0, and lastBytesLive is the initial heap's
       * size on processor 0 (0 on the others). See MPL.GC for the statistics
       * MPL keeps.
       *)
      structure Statistics :
         sig
            val bytesAllocated: unit -> IntInf.int
            val lastBytesLive: unit -> IntInf.int
            val numCopyingGCs: unit -> IntInf.int
            val numMarkCompactGCs: unit -> IntInf.int
            val numMinorGCs: unit -> IntInf.int
            val maxBytesLive: unit -> IntInf.int

            val localGCTimeOfProc : int -> Time.time
            val promoTimeOfProc : int -> Time.time
         end
   end

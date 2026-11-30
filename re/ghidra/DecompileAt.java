// Decompiles the functions at the given addresses (creating them first if Ghidra hadn't).
// usage (headless): -postScript DecompileAt.java <out.c> <addr> [<addr>...]   (Thumb: odd addr ok)
//@category MKD
import ghidra.app.decompiler.*;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.*;
import java.io.*;

public class DecompileAt extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] a = getScriptArgs();
        DecompInterface dec = new DecompInterface();
        dec.openProgram(currentProgram);
        try (PrintWriter w = new PrintWriter(new File(a[0]))) {
            for (int i = 1; i < a.length; i++) {
                long v = Long.decode(a[i]) & ~1L;
                Address addr = toAddr(v);
                Function f = getFunctionContaining(addr);
                if (f == null) { disassemble(addr); f = createFunction(addr, null); }
                if (f == null) { w.printf("// no function at %s%n%n", addr); continue; }
                DecompileResults r = dec.decompileFunction(f, 120, monitor);
                w.printf("// ===== %s @ %s (asked %s) =====%n", f.getName(), f.getEntryPoint(), a[i]);
                w.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "// failed: " + r.getErrorMessage());
            }
        }
        dec.dispose();
    }
}

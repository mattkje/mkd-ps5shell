// Decompiles every function whose instructions use any of the given 32-bit constants (as an
// immediate or a literal-pool value), e.g. page hashes from an RCO.
// usage (headless): -postScript FindConstant.java <out.c> <hex> [<hex>...]
//@category MKD
import ghidra.app.decompiler.*;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.address.*;
import ghidra.program.model.symbol.*;
import java.io.*;
import java.util.*;

public class FindConstant extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] a = getScriptArgs();
        DecompInterface dec = new DecompInterface();
        dec.openProgram(currentProgram);
        Memory mem = currentProgram.getMemory();
        try (PrintWriter w = new PrintWriter(new File(a[0]))) {
            for (int i = 1; i < a.length; i++) {
                long v = Long.parseLong(a[i].replace("0x", ""), 16);
                byte[] pat = { (byte) v, (byte) (v >> 8), (byte) (v >> 16), (byte) (v >> 24) };
                Set<Function> fs = new TreeSet<>((x, y) -> x.getEntryPoint().compareTo(y.getEntryPoint()));
                Address start = currentProgram.getMinAddress();
                while (true) {
                    Address hit = mem.findBytes(start, pat, null, true, monitor);
                    if (hit == null) break;
                    for (Reference r : getReferencesTo(hit)) {
                        Function f = getFunctionContaining(r.getFromAddress());
                        if (f != null) fs.add(f);
                    }
                    Function f = getFunctionContaining(hit);
                    if (f != null) fs.add(f);
                    start = hit.add(1);
                }
                w.printf("// ##### 0x%08X: %d functions%n", v, fs.size());
                for (Function f : fs) {
                    DecompileResults r = dec.decompileFunction(f, 120, monitor);
                    w.printf("// ===== %s @ %s =====%n", f.getName(), f.getEntryPoint());
                    w.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "// failed");
                }
            }
        }
        dec.dispose();
    }
}

// Decompiles up to N callers of each named function.
// usage (headless): -postScript CallersOf.java <out.c> <max-per-name> <function-name> [...]
//@category MKD
import ghidra.app.decompiler.*;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import java.io.*;
import java.util.*;

public class CallersOf extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] a = getScriptArgs();
        int max = Integer.parseInt(a[1]);
        DecompInterface dec = new DecompInterface();
        dec.openProgram(currentProgram);
        try (PrintWriter w = new PrintWriter(new File(a[0]))) {
            for (int i = 2; i < a.length; i++) {
                List<Function> targets = getGlobalFunctions(a[i]);
                Set<Function> callers = new LinkedHashSet<>();
                for (Function t : targets)
                    for (Reference r : getReferencesTo(t.getEntryPoint())) {
                        Function f = getFunctionContaining(r.getFromAddress());
                        if (f != null) callers.add(f);
                    }
                w.printf("// ##### %s: %d callers%n", a[i], callers.size());
                int n = 0;
                for (Function f : callers) {
                    if (n++ >= max) break;
                    DecompileResults r = dec.decompileFunction(f, 120, monitor);
                    w.printf("// ===== %s @ %s =====%n", f.getName(), f.getEntryPoint());
                    w.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "// failed");
                }
            }
        }
        dec.dispose();
    }
}

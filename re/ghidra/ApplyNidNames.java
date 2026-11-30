// Renames NID-named imports (e.g. ScePafWidget_9D304F4A) from a TSV made by tools/paf_nids.py:
// library, kind, nid (LE), nid (BE), mangled, demangled. The new name is the demangled one
// without its argument list, "::" as "__" (overloads get the NID appended).
// usage (headless): -postScript ApplyNidNames.java <nids.tsv>
//@category MKD
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.SourceType;
import java.io.*;
import java.util.*;
import java.util.regex.*;

public class ApplyNidNames extends GhidraScript {
    @Override
    public void run() throws Exception {
        Map<String, String> names = new HashMap<>();
        try (BufferedReader r = new BufferedReader(new FileReader(getScriptArgs()[0]))) {
            for (String line; (line = r.readLine()) != null; ) {
                String[] c = line.split("\t");
                if (c.length < 6) continue;
                String d = c[5];
                int paren = d.indexOf('(');
                if (paren > 0) d = d.substring(0, paren);
                d = d.replace("::", "__").replaceAll("[^A-Za-z0-9_~]", "_");
                names.put(c[0] + "_" + c[2], d);
            }
        }
        Pattern p = Pattern.compile("^(Sce\\w+?)_([0-9A-F]{8})$");
        Set<String> used = new HashSet<>();
        int n = 0;
        for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
            Matcher m = p.matcher(f.getName());
            if (!m.matches()) continue;
            String name = names.get(m.group(1) + "_" + m.group(2));
            if (name == null) continue;
            if (!used.add(name)) name = name + "_" + m.group(2);
            f.setName(name, SourceType.IMPORTED);
            f.setComment(m.group(1) + " NID 0x" + m.group(2));
            n++;
        }
        println("renamed " + n);
    }
}

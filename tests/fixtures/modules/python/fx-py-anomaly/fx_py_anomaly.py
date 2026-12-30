"""fx-py-anomaly: reads an array from a store, works on it with numpy and publishes a new store: the
Python twin of the C++ fixture module anomaly-module, with its parameters, input and output.

Each invoke opens the store whose reference is the member "store" of input in, or, when there is
none, the one that the parameter path names (with the parameter directory_sha256, when it is
given), and reads its array "concentration", of the axes time and cell. It publishes each cell's
mean and standard deviation over time, how far each element is from its cell's mean, in standard
deviations, and the array it read, as the store anomaly-<tick>.zarr, with a digest unless the
parameter digest is false. Output out is {"store": <store reference>, "mean": [...]}.
"""

from praenora import sdk


class Anomaly(sdk.Module):
    def __init__(self, context):
        super().__init__(context)
        self.parameters = context.document["parameters"]
        service = context.host.get_service("praenora.array-store", 0)
        self.stores = service.session(context)  # this instance's session; nothing is shared

    def open_source(self, inputs):
        if "in" in inputs and "store" in inputs["in"]["data"]:
            return self.stores.open(inputs["in"]["data"]["store"])
        return self.stores.open_path(self.parameters["path"],
                                     self.parameters.get("directory_sha256"))

    def invoke(self, document):
        # Zarr to numpy: one copy, from the chunks into the memory of the numpy.ndarray.
        with self.open_source(document["inputs"]) as source:
            field = source.read("concentration")

        # Ordinary numpy on that memory.
        mean = field.mean(axis=0)
        deviation = field.std(axis=0)
        anomaly = (field - mean) / deviation

        # numpy to Zarr: written from the memory of the arrays.
        with self.stores.create("anomaly-%d.zarr" % document["tick"],
                                digest=self.parameters.get("digest", True)) as result:
            result.write("mean", mean, ("cell",), {"units": "mM"})
            result.write("deviation", deviation, ("cell",), {"units": "mM"})
            result.write("anomaly", anomaly, ("time", "cell"))
            result.write("concentration", field, ("time", "cell"), {"units": "mM"})
            reference = result.commit()

        # {"href": "<step>/anomaly-0.zarr", "directory_sha256": "..."}: what the next step opens.
        return {"outputs": {"out": {"data": {"store": reference, "mean": mean.tolist()}}}}
